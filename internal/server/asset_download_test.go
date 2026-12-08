package server

import (
	"bytes"
	"context"
	"crypto/sha256"
	"fmt"
	"net/http"
	"net/http/httptest"
	"os"
	"path/filepath"
	"reflect"
	"strconv"
	"testing"
	"time"
)

func TestAssetDownloadResumesAndVerifiesBeforePublish(t *testing.T) {
	data := []byte("0123456789abcdefghij")
	for _, mode := range []string{"range", "ignore", "bad-range", "stale-prefix", "416"} {
		t.Run(mode, func(t *testing.T) {
			var ranges []string
			server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
				want := r.Header.Get("Range")
				ranges = append(ranges, want)
				if want == "bytes=7-" && mode != "ignore" {
					if mode == "416" {
						w.WriteHeader(http.StatusRequestedRangeNotSatisfiable)
						return
					}
					start := 7
					if mode == "bad-range" {
						start = 9
					}
					w.Header().Set("Content-Range", fmt.Sprintf("bytes %d-19/20", start))
					w.WriteHeader(http.StatusPartialContent)
					w.Write(data[start:])
					return
				}
				w.Write(data)
			}))
			defer server.Close()
			target := filepath.Join(t.TempDir(), "model")
			prefix := data[:7]
			if mode == "stale-prefix" {
				prefix = []byte("outdate")
			}
			if err := os.WriteFile(target+".download", prefix, 0644); err != nil {
				t.Fatal(err)
			}
			spec := ModelAssetSpec{Name: "test", URL: server.URL, SHA256: fmt.Sprintf("%x", sha256.Sum256(data))}
			for i := 0; i < 2; i++ {
				if err := DownloadAndVerifyAsset(context.Background(), server.Client(), spec, target, nil); err != nil {
					t.Fatal(err)
				}
			}
			want := []string{"bytes=7-"}
			if mode == "bad-range" || mode == "stale-prefix" || mode == "416" {
				want = append(want, "")
			}
			if !reflect.DeepEqual(ranges, want) {
				t.Fatalf("request ranges %q, want %q", ranges, want)
			}
			got, err := os.ReadFile(target)
			if err != nil || !bytes.Equal(got, data) {
				t.Fatalf("installed bytes %q, err %v", got, err)
			}
		})
	}
}

func TestAssetDownloadKeepsCanceledPrefixAndRejectsConcurrentWriter(t *testing.T) {
	data := bytes.Repeat([]byte("abc"), 327680)
	half := len(data) / 2
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		if r.Header.Get("Range") == fmt.Sprintf("bytes=%d-", half) {
			w.Header().Set("Content-Range", fmt.Sprintf("bytes %d-%d/%d", half, len(data)-1, len(data)))
			w.WriteHeader(206)
			w.Write(data[half:])
			return
		}
		w.Header().Set("Content-Length", strconv.Itoa(len(data)))
		w.Write(data[:half])
		w.(http.Flusher).Flush()
		<-r.Context().Done()
	}))
	defer server.Close()
	target := filepath.Join(t.TempDir(), "model")
	spec := ModelAssetSpec{Name: "test", URL: server.URL, SHA256: fmt.Sprintf("%x", sha256.Sum256(data))}
	ctx, cancel := context.WithCancel(context.Background())
	defer cancel()
	done := make(chan error, 1)
	go func() { done <- DownloadAndVerifyAsset(ctx, server.Client(), spec, target, nil) }()
	deadline := time.Now().Add(3 * time.Second)
	for {
		if st, err := os.Stat(target + ".download"); err == nil && st.Size() == int64(half) {
			break
		}
		if time.Now().After(deadline) {
			cancel()
			<-done
			t.Fatal("prefix not saved")
		}
		time.Sleep(5 * time.Millisecond)
	}
	if err := DownloadAndVerifyAsset(ctx, server.Client(), spec, target, nil); err == nil {
		t.Fatal("second writer accepted")
	}
	cancel()
	if err := <-done; err == nil {
		t.Fatal("canceled transfer succeeded")
	}
	if _, err := os.Stat(target); !os.IsNotExist(err) {
		t.Fatalf("premature target: %v", err)
	}
	if b, err := os.ReadFile(target + ".download"); err != nil || !bytes.Equal(b, data[:half]) {
		t.Fatalf("saved prefix %d, %v", len(b), err)
	}
	retryCtx, stop := context.WithTimeout(context.Background(), 3*time.Second)
	defer stop()
	if err := DownloadAndVerifyAsset(retryCtx, server.Client(), spec, target, nil); err != nil {
		t.Fatal(err)
	}
}

func TestAssetDownloadReconnectsAfterTruncatedBody(t *testing.T) {
	payload := []byte("persistent model bytes")
	var ranges []string
	server := httptest.NewServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		ranges = append(ranges, r.Header.Get("Range"))
		if len(ranges) == 1 {
			w.Header().Set("Content-Length", strconv.Itoa(len(payload)))
			w.Write(payload[:5])
			return
		}
		w.Header().Set("Content-Range", fmt.Sprintf("bytes 5-%d/%d", len(payload)-1, len(payload)))
		w.WriteHeader(http.StatusPartialContent)
		w.Write(payload[5:])
	}))
	defer server.Close()
	target := filepath.Join(t.TempDir(), "model")
	spec := ModelAssetSpec{Name: "fixture", URL: server.URL, SHA256: fmt.Sprintf("%x", sha256.Sum256(payload))}
	if err := DownloadAndVerifyAsset(context.Background(), server.Client(), spec, target, nil); err != nil {
		t.Fatal(err)
	}
	if !reflect.DeepEqual(ranges, []string{"", "bytes=5-"}) {
		t.Fatalf("request ranges %q", ranges)
	}
	got, err := os.ReadFile(target)
	if err != nil || !bytes.Equal(got, payload) {
		t.Fatalf("published %q, error %v", got, err)
	}
}
