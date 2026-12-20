package server

import (
	"archive/zip"
	"bytes"
	"crypto/rand"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"io"
	"net/http"
	"path/filepath"
	"sort"
	"strconv"
	"strings"
	"time"

	"prism-t/internal/archive"
	"prism-t/internal/source"
)

// Hold compressed input only. Never extract archive paths to disk or write a work
// into the translation library. Dropped connections are reclaimed on idle expiry.
const bookLimit = 256 << 20
const bookPageLimit = 40 << 20

type bookEntry struct {
	name string
	file *zip.File
	raw  []byte
}

type readerBook struct {
	pages    []bookEntry
	size     int
	expiry   *time.Timer
	deadline time.Time
}

func (b *readerBook) add(name string, data []byte) error {
	b.size += len(data)
	if len(data) == 0 || b.size > bookLimit {
		return errors.New("empty input or book exceeds 256 MiB")
	}
	if archive.IsSupportedImage(name) {
		if len(data) > bookPageLimit {
			return errors.New("image exceeds 40 MiB")
		}
		b.pages = append(b.pages, bookEntry{name: name, raw: data})
	} else {
		zr, err := zip.NewReader(bytes.NewReader(data), int64(len(data)))
		if err != nil {
			return err
		}
		for _, f := range zr.File {
			if f.FileInfo().IsDir() || strings.HasPrefix(filepath.Base(f.Name), ".") || !archive.IsSupportedImage(f.Name) {
				continue
			}
			if f.UncompressedSize64 > bookPageLimit || len(f.Name) > 4096 || len(b.pages) >= 10000 {
				return errors.New("archive exceeds reader limits")
			}
			b.pages = append(b.pages, bookEntry{name: name + "/" + f.Name, file: f})
		}
	}
	if len(b.pages) > 10000 {
		return errors.New("book exceeds 10000 pages")
	}
	return nil
}

func (s *Server) handleOpenBook(w http.ResponseWriter, r *http.Request) {
	b := new(readerBook)
	h := sha256.New()
	r.Body = http.MaxBytesReader(w, r.Body, bookLimit+(4<<20))
	if strings.HasPrefix(r.Header.Get("Content-Type"), "multipart/form-data") {
		parts, err := r.MultipartReader()
		if err != nil {
			writeErr(w, 400, "invalid book upload")
			return
		}
		for {
			part, e := parts.NextPart()
			if e == io.EOF {
				break
			}
			if e != nil || part.FormName() != "files" || part.FileName() == "" {
				writeErr(w, 400, "expected image or archive files")
				return
			}
			data, e := io.ReadAll(io.LimitReader(part, int64(bookLimit-b.size+1)))
			if e != nil {
				writeErr(w, 400, "invalid book upload")
				return
			}
			if e = b.add(part.FileName(), data); e != nil {
				writeErr(w, 422, e.Error())
				return
			}
			h.Write([]byte(part.FileName()))
			h.Write(data)
		}
	} else {
		var req struct {
			URL      string `json:"archive_url"`
			SourceID int64  `json:"source_id"`
		}
		if json.NewDecoder(io.LimitReader(r.Body, 1<<20)).Decode(&req) != nil {
			writeErr(w, 400, "invalid book request")
			return
		}
		client, _, err := s.sourceSession(r.Context(), req.SourceID, nil, req.URL)
		if err != nil {
			writeFailure(w, 400, err)
			return
		}
		data, err := client.ReadArchive(r.Context(), req.URL)
		if err != nil {
			writeFailure(w, 502, err)
			return
		}
		if err = b.add("remote.cbz", data); err != nil {
			writeErr(w, 422, err.Error())
			return
		}
		h.Write(data)
	}
	if len(b.pages) == 0 {
		writeErr(w, 422, "no supported pages in book")
		return
	}
	sort.SliceStable(b.pages, func(i, j int) bool { return archive.NaturalLess(b.pages[i].name, b.pages[j].name) })
	id := rand.Text()
	if r.Context().Err() != nil {
		return
	}
	if !s.books.add(id, b) {
		writeErr(w, 503, "close another book and retry")
		return
	}
	writeJSON(w, 200, map[string]any{"id": id, "count": len(b.pages), "digest": hex.EncodeToString(h.Sum(nil))})
}

func (s *Server) handleBookPage(w http.ResponseWriter, r *http.Request) {
	id := r.PathValue("book")
	c := &s.books
	if r.Method == http.MethodDelete {
		c.drop(id)
		w.WriteHeader(204)
		return
	}
	i, err := strconv.Atoi(r.PathValue("index"))
	if err != nil {
		writeErr(w, 400, "invalid page index")
		return
	}
	page, ok := c.page(id, i)
	if !ok {
		writeErr(w, 404, "book expired or page missing; reopen the book")
		return
	}
	data := page.raw
	if page.file != nil {
		rc, e := page.file.Open()
		if e != nil {
			writeErr(w, 422, "cannot open archive page")
			return
		}
		defer rc.Close()
		data, e = io.ReadAll(io.LimitReader(rc, bookPageLimit+1))
		if e != nil || len(data) > bookPageLimit {
			writeErr(w, 422, "corrupt or oversized page")
			return
		}
	}
	png, err := source.ReaderPNG(data, 0)
	if err != nil {
		writeFailure(w, 422, err)
		return
	}
	w.Header().Set("Cache-Control", "private, no-store")
	w.Header().Set("Content-Type", "image/png")
	w.Write(png)
}
