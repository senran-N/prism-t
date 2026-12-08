package server

import (
	"context"
	"crypto/sha256"
	"encoding/hex"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"os"
	"path/filepath"
	"regexp"
	"strconv"
	"strings"
	"time"

	"prism-t/internal/version"
)

var assetRange = regexp.MustCompile(`^bytes ([0-9]+)-([0-9]+)/([0-9]+)$`)
var errMoreRanges = errors.New("more ranges available")

// DownloadAndVerifyAsset reuses verified files and resumes pinned assets from .download.
func DownloadAndVerifyAsset(ctx context.Context, client *http.Client, spec ModelAssetSpec, target string, progress func(int64, int64)) error {
	return downloadAsset(ctx, client, spec, []string{spec.URL}, target, progress)
}

func assetSHA(path string) (string, error) {
	f, err := os.Open(path)
	if err != nil {
		return "", err
	}
	defer f.Close()
	h := sha256.New()
	if _, err := io.Copy(h, f); err != nil {
		return "", err
	}
	return hex.EncodeToString(h.Sum(nil)), nil
}

func saveAssetProvenance(spec ModelAssetSpec, path, source, digest string) error {
	st, err := os.Stat(path)
	if err != nil {
		return err
	}
	data, err := json.MarshalIndent(map[string]any{"name": spec.Name, "source": source, "sha256": digest, "bytes": st.Size()}, "", "  ")
	if err != nil {
		return err
	}
	target := path + ".provenance.json"
	if err := os.WriteFile(target+".tmp", append(data, '\n'), 0644); err != nil {
		return err
	}
	return os.Rename(target+".tmp", target)
}

func downloadAsset(ctx context.Context, client *http.Client, spec ModelAssetSpec, urls []string, target string, progress func(int64, int64)) error {
	if err := os.MkdirAll(filepath.Dir(target), 0755); err != nil {
		return err
	}
	// Both installers lock byte zero of this persistent file. Deleting a lock
	// file after unlock would let later writers lock different inodes.
	lock, err := os.OpenFile(target+".download.lock", os.O_CREATE|os.O_RDWR, 0644)
	if err != nil {
		return err
	}
	defer lock.Close()
	if err = lockAsset(lock); err != nil {
		return fmt.Errorf("cannot lock download %s (another installer may be active): %w", spec.Name, err)
	}
	if client == nil {
		client = &http.Client{Timeout: 30 * time.Minute}
	}
	partial := target + ".download"
	expected := strings.ToLower(strings.TrimSpace(spec.SHA256))
	if expected != "" {
		if digest, err := hex.DecodeString(expected); err != nil || len(digest) != sha256.Size {
			return fmt.Errorf("invalid SHA-256 for %s", spec.Name)
		}
	}
	publish := func(source, digest string) error {
		if err := ctx.Err(); err != nil {
			return err
		}
		if err := os.Rename(partial, target); err != nil {
			return err
		}
		return saveAssetProvenance(spec, target, source, digest)
	}
	if expected != "" {
		// Recover a completed transfer even if the process died just before rename.
		for _, path := range []string{target, partial} {
			if err := ctx.Err(); err != nil {
				return err
			}
			digest, err := assetSHA(path)
			if err != nil && !os.IsNotExist(err) {
				return err
			}
			if digest == expected {
				if path == partial {
					return publish(spec.URL, digest)
				}
				return saveAssetProvenance(spec, target, spec.URL, digest)
			}
		}
	}
	// Try the mirror and origin in order before backing off on transient failures.
	for attempt := 0; attempt < 3; attempt++ {
		retry := false
		for _, source := range urls {
			for {
				if ctx.Err() != nil {
					return ctx.Err()
				}
				var temporary bool
				temporary, err = receiveAsset(ctx, client, spec.Name, source, partial, expected, progress)
				if errors.Is(err, errMoreRanges) {
					continue
				}
				if err == nil {
					digest, hashErr := assetSHA(partial)
					if hashErr != nil {
						return hashErr
					}
					if expected == "" || digest == expected {
						return publish(source, digest)
					}
					if removeErr := os.Remove(partial); removeErr != nil {
						return removeErr
					}
					err = fmt.Errorf("%s: sha256 mismatch (got %s, want %s)", spec.Name, digest, expected)
				}
				retry = retry || temporary
				break
			}
		}
		if !retry || attempt == 2 {
			break
		}
		select {
		case <-ctx.Done():
			return ctx.Err()
		case <-time.After(time.Duration(1<<attempt) * 250 * time.Millisecond):
		}
	}
	if ctx.Err() != nil {
		return ctx.Err()
	}
	return err
}

// A pin identifies the exact bytes even when a mirror and origin have unrelated ETags.
func receiveAsset(ctx context.Context, client *http.Client, name, source, partial, expected string, progress func(int64, int64)) (bool, error) {
	var offset int64
	if expected != "" {
		st, err := os.Stat(partial)
		if err == nil {
			offset = st.Size()
		} else if !os.IsNotExist(err) {
			return false, err
		}
	}
	req, err := http.NewRequestWithContext(ctx, http.MethodGet, source, nil)
	if err != nil {
		return false, err
	}
	req.Header.Set("User-Agent", version.ProductName+"/"+version.Version)
	req.Header.Set("Accept-Encoding", "identity")
	if offset > 0 {
		req.Header.Set("Range", fmt.Sprintf("bytes=%d-", offset))
	}
	resp, err := client.Do(req)
	if err != nil {
		return true, err
	}
	defer resp.Body.Close()

	flags := os.O_CREATE | os.O_WRONLY | os.O_TRUNC
	total := resp.ContentLength
	end := total
	reset := func(msg string) (bool, error) {
		if offset > 0 {
			if err := os.Remove(partial); err != nil {
				return false, err
			}
		}
		return offset > 0, fmt.Errorf("%s: %s", name, msg)
	}
	switch resp.StatusCode {
	case http.StatusOK:
		offset = 0
	case http.StatusPartialContent:
		m := assetRange.FindStringSubmatch(resp.Header.Get("Content-Range"))
		if offset == 0 || m == nil {
			return reset("invalid Content-Range")
		}
		first, e1 := strconv.ParseInt(m[1], 10, 64)
		last, e2 := strconv.ParseInt(m[2], 10, 64)
		size, e3 := strconv.ParseInt(m[3], 10, 64)
		if e1 != nil || e2 != nil || e3 != nil || first != offset || last < first || last >= size || (resp.ContentLength >= 0 && resp.ContentLength != last-first+1) {
			return reset("Content-Range does not match saved bytes")
		}
		total, end = size, last+1
		flags = os.O_APPEND | os.O_WRONLY
	case http.StatusRequestedRangeNotSatisfiable:
		return reset("saved range no longer available")
	default:
		return resp.StatusCode >= 500 || resp.StatusCode == 408 || resp.StatusCode == 429, fmt.Errorf("download %s: HTTP %d", name, resp.StatusCode)
	}
	if enc := resp.Header.Get("Content-Encoding"); enc != "" && !strings.EqualFold(enc, "identity") {
		return false, fmt.Errorf("%s: unexpected Content-Encoding %q", name, enc)
	}
	f, err := os.OpenFile(partial, flags, 0644)
	if err != nil {
		return false, err
	}
	written := offset
	if progress != nil {
		progress(written, total)
	}
	buf := make([]byte, 256*1024)
	lastReport := time.Now()
	for {
		n, readErr := resp.Body.Read(buf)
		if n > 0 {
			if end >= 0 && int64(n) > end-written {
				f.Close()
				return reset("response exceeds declared range")
			}
			if _, err = f.Write(buf[:n]); err != nil {
				f.Close()
				return false, err
			}
			written += int64(n)
			if progress != nil && time.Since(lastReport) >= 250*time.Millisecond {
				progress(written, total)
				lastReport = time.Now()
			}
		}
		if readErr != nil {
			if err = f.Close(); err != nil {
				return false, err
			}
			if progress != nil {
				progress(written, total)
			}
			if readErr != io.EOF {
				return true, readErr
			}
			break
		}
	}
	if written == 0 || (end >= 0 && written != end) {
		return true, io.ErrUnexpectedEOF
	}
	if total >= 0 && written < total {
		return true, errMoreRanges
	}
	// A resumed digest mismatch gets one clean retry without the stale prefix.
	return offset > 0, nil
}
