package server

import (
	"crypto/sha256"
	"encoding/hex"
	"errors"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"sort"
	"strings"

	"golang.org/x/image/font/sfnt"
)

type studioFont struct {
	ID   string `json:"id"`
	Name string `json:"name"`
}

func fontName(data []byte) (string, error) {
	f, err := sfnt.Parse(data)
	if err != nil {
		return "", err
	}
	name, err := f.Name(nil, sfnt.NameIDFull)
	if err != nil || strings.TrimSpace(name) == "" {
		name, err = f.Name(nil, sfnt.NameIDPostScript)
	}
	if err != nil || name == "" || f.NumGlyphs() == 0 {
		return "", errors.New("invalid font")
	}
	return name, nil
}
func (s *Server) handleFonts(w http.ResponseWriter, r *http.Request) {
	dir := filepath.Join(s.currentConfig().DataDir, "fonts")
	if r.Method == http.MethodPost {
		const limit = 64 << 20
		r.Body = http.MaxBytesReader(w, r.Body, limit+(1<<20))
		reader, err := r.MultipartReader()
		if err != nil {
			writeErr(w, 400, "expected a font upload")
			return
		}
		part, err := reader.NextPart()
		if err != nil || part.FormName() != "font" {
			writeErr(w, 400, "missing font file")
			return
		}
		data, err := io.ReadAll(io.LimitReader(part, limit+1))
		if err != nil || len(data) > limit {
			writeErr(w, 413, "font exceeds 64 MiB")
			return
		}
		name, err := fontName(data)
		if err != nil {
			writeErr(w, 400, "无法识别字体，请选择有效的单字体 TTF 或 OTF 文件")
			return
		}
		sum := sha256.Sum256(data)
		id := hex.EncodeToString(sum[:])
		dst := filepath.Join(dir, id+".font")
		if err = os.MkdirAll(dir, 0700); err == nil {
			if _, statErr := os.Stat(dst); errors.Is(statErr, os.ErrNotExist) {
				var tmp *os.File
				if tmp, err = os.CreateTemp(dir, ".import-*"); err == nil {
					defer os.Remove(tmp.Name())
					_, err = tmp.Write(data)
					closeErr := tmp.Close()
					if err == nil {
						err = closeErr
					}
					if err == nil {
						err = os.Rename(tmp.Name(), dst)
					}
				}
			} else {
				err = statErr
			}
		}
		if err != nil {
			writeFailure(w, 500, err)
			return
		}
		writeJSON(w, 200, studioFont{id, name})
		return
	}
	files, err := os.ReadDir(dir)
	if err != nil && !errors.Is(err, os.ErrNotExist) {
		writeFailure(w, 500, err)
		return
	}
	fonts := []studioFont{}
	for _, entry := range files {
		id, ok := strings.CutSuffix(entry.Name(), ".font")
		if !ok || len(id) != 64 || !entry.Type().IsRegular() {
			continue
		}
		if _, e := hex.DecodeString(id); e != nil {
			continue
		}
		file, e := os.Open(filepath.Join(dir, entry.Name()))
		if e != nil {
			continue
		}
		font, e := sfnt.ParseReaderAt(file)
		if e == nil {
			name, _ := font.Name(nil, sfnt.NameIDFull)
			if name == "" {
				name, _ = font.Name(nil, sfnt.NameIDPostScript)
			}
			if name != "" {
				fonts = append(fonts, studioFont{id, name})
			}
		}
		file.Close()
	}
	sort.SliceStable(fonts, func(i, j int) bool { return fonts[i].Name < fonts[j].Name })
	writeJSON(w, 200, fonts)
}
