package source

import (
	"archive/zip"
	"bufio"
	"bytes"
	"context"
	"fmt"
	"image"
	"io"
	"net/http"
	"net/url"
	"path"
	"strings"
	"sync"
	"time"

	"prism-t/internal/apperr"
	"prism-t/internal/archive"
	"prism-t/internal/config"
)

const (
	DefaultMangaDexBase = "https://api.mangadex.org"
	defaultUserAgent    = "Prism-T/1.0 (Lossless Comic Localization Workbench)"
	maxDownloadBytes    = 256 << 20 // 256 MiB safety cap for remote archives
	maxImageBytes       = 40 << 20  // 40 MiB per page
)

// ComicEntry represents a comic book returned by a catalog or search query.
type ComicEntry struct {
	ID            string         `json:"id"`
	Title         string         `json:"title"`
	Description   string         `json:"description,omitempty"`
	CoverURL      string         `json:"cover_url,omitempty"`
	SourceKind    string         `json:"source_kind"`
	URL           string         `json:"url"`
	FormatProfile string         `json:"format_profile,omitempty"`
	Languages     []string       `json:"languages,omitempty"`
	Tags          []string       `json:"tags,omitempty"`
	Chapters      []ChapterEntry `json:"chapters,omitempty"`
}

// ChapterEntry represents a selectable chapter or downloadable unit inside a comic source.
type ChapterEntry struct {
	ID                string      `json:"id"`
	Title             string      `json:"title"`
	ChapterNum        string      `json:"chapter_num,omitempty"`
	Volume            string      `json:"volume,omitempty"`
	Language          string      `json:"language,omitempty"`
	PageCount         int         `json:"page_count,omitempty"`
	SourceKind        string      `json:"source_kind"`
	URL               string      `json:"url"`
	ArchiveURL        string      `json:"archive_url,omitempty"`
	Pages             []PageAsset `json:"pages,omitempty"`
	PublishAt         string      `json:"publish_at,omitempty"`
	UnavailableReason string      `json:"unavailable_reason,omitempty"`
}

// PageAsset describes one remote comic page ready to stream-download.
type PageAsset struct {
	Index    int               `json:"index"`
	Filename string            `json:"filename"`
	URL      string            `json:"url"`
	Headers  map[string]string `json:"headers,omitempty"`
}

type BrowseOptions struct {
	Language  string
	DataSaver bool
	Offset    int
	Limit     int
}

// BrowseResult is the unified response of probing/browsing any comic source.
type BrowseResult struct {
	WorkTitle         string         `json:"work_title,omitempty"`
	ChapterTitle      string         `json:"chapter_title,omitempty"`
	Kind              string         `json:"kind"` // "comics" | "chapters" | "pages" | "archive"
	Title             string         `json:"title,omitempty"`
	SourceKind        string         `json:"source_kind"`
	Comics            []ComicEntry   `json:"comics,omitempty"`
	Chapters          []ChapterEntry `json:"chapters,omitempty"`
	Pages             []PageAsset    `json:"pages,omitempty"`
	ArchiveURL        string         `json:"archive_url,omitempty"`
	NextURL           string         `json:"next_url,omitempty"`
	NextOffset        int            `json:"next_offset,omitempty"`
	MangaDexChapterID string         `json:"mangadex_chapter_id,omitempty"`
}

// StreamedPage carries a downloaded page (or error) in reading order.
type StreamedPage = archive.StreamedPage

// Client handles remote comic source discovery and streaming page downloads.
type Client struct {
	mu           sync.RWMutex
	HTTP         *http.Client
	MangaDexBase string
	proxyURL     string
}

// NewClient creates a comic source client honoring standard HTTP(S)_PROXY settings.
func NewClient() *Client {
	return NewClientWithProxy("")
}

// NewClientWithProxy creates a comic source client routed through proxyURL when non-empty.
func NewClientWithProxy(proxyURL string) *Client {
	return &Client{
		HTTP: &http.Client{
			Transport: config.NewHTTPTransport(proxyURL),
			Timeout:   45 * time.Second,
		},
		MangaDexBase: DefaultMangaDexBase,
		proxyURL:     strings.TrimSpace(proxyURL),
	}
}

// SetProxy updates the outbound proxy URL used by this client's HTTP transport.
func (c *Client) SetProxy(proxyURL string) {
	if c == nil {
		return
	}
	trimmed := strings.TrimSpace(proxyURL)
	c.mu.Lock()
	defer c.mu.Unlock()
	c.proxyURL = trimmed
	timeout := 45 * time.Second
	if c.HTTP != nil && c.HTTP.Timeout > 0 {
		timeout = c.HTTP.Timeout
	}
	c.HTTP = &http.Client{
		Transport: config.NewHTTPTransport(trimmed),
		Timeout:   timeout,
	}
}

func (c *Client) httpClient() *http.Client {
	if c != nil {
		c.mu.RLock()
		cl := c.HTTP
		c.mu.RUnlock()
		if cl != nil {
			return cl
		}
	}
	return NewClient().HTTP
}

func (c *Client) mdBase() string {
	if c != nil && strings.TrimSpace(c.MangaDexBase) != "" {
		return strings.TrimRight(c.MangaDexBase, "/")
	}
	return DefaultMangaDexBase
}

// ValidateHTTPURL ensures only http/https URLs are fetched.
func ValidateHTTPURL(raw string) (*url.URL, error) {
	u, err := url.Parse(strings.TrimSpace(raw))
	if err != nil {
		return nil, apperr.Wrap(http.StatusBadRequest, "invalid_request", "invalid source URL", err)
	}
	if u.Scheme != "http" && u.Scheme != "https" {
		return nil, apperr.New(http.StatusBadRequest, "invalid_request", "use an http or https source URL")
	}
	if u.Hostname() == "" {
		return nil, apperr.New(http.StatusBadRequest, "invalid_request", "source URL is missing its host")
	}
	return u, nil
}

func (c *Client) doGet(ctx context.Context, targetURL string, headers map[string]string, limit int64) ([]byte, string, error) {
	body, ct, _, err := c.doGetResolved(ctx, targetURL, headers, limit)
	return body, ct, err
}

func (c *Client) doGetResolved(ctx context.Context, targetURL string, headers map[string]string, limit int64) ([]byte, string, string, error) {
	return c.getSource(ctx, targetURL, headers, limit, false)
}

func (c *Client) getSource(ctx context.Context, targetURL string, headers map[string]string, limit int64, metadataOnlyForMedia bool) ([]byte, string, string, error) {
	u, err := ValidateHTTPURL(targetURL)
	if err != nil {
		return nil, "", "", err
	}
	client := c.WithOriginHeaders(targetURL, headers).httpClient()
	if u.User != nil {
		u.User = nil
		targetURL = u.String()
	}
	var lastErr error
	for attempt := 0; attempt < 3; attempt++ {
		if attempt > 0 {
			select {
			case <-ctx.Done():
				return nil, "", "", ctx.Err()
			case <-time.After(time.Duration(attempt) * 600 * time.Millisecond):
			}
		}
		req, err := http.NewRequestWithContext(ctx, http.MethodGet, targetURL, nil)
		if err != nil {
			return nil, "", "", err
		}
		req.Header.Set("User-Agent", defaultUserAgent)
		resp, err := client.Do(req)
		if err != nil {
			lastErr = err
			continue
		}
		if resp.StatusCode < 200 || resp.StatusCode >= 300 {
			_ = resp.Body.Close()
			switch resp.StatusCode {
			case http.StatusUnauthorized, http.StatusForbidden:
				return nil, "", "", apperr.New(http.StatusBadGateway, "source_access_denied", fmt.Sprintf("source denied access (HTTP %d); check the saved source credentials or chapter availability", resp.StatusCode))
			case http.StatusNotFound, http.StatusGone:
				return nil, "", "", apperr.New(http.StatusBadGateway, "source_item_unavailable", fmt.Sprintf("the source item is no longer available (HTTP %d)", resp.StatusCode))
			case http.StatusTooManyRequests:
				return nil, "", "", apperr.New(http.StatusTooManyRequests, "rate_limited", "the comic source is rate limiting requests; retry later")
			}
			lastErr = fmt.Errorf("source returned HTTP %d", resp.StatusCode)
			if resp.StatusCode >= 500 {
				continue
			}
			return nil, "", "", apperr.New(http.StatusBadGateway, "upstream_error", lastErr.Error())
		}
		finalURL := targetURL
		if resp.Request != nil && resp.Request.URL != nil {
			finalURL = resp.Request.URL.String()
		}
		ct := resp.Header.Get("Content-Type")
		var reader io.Reader = resp.Body
		if metadataOnlyForMedia {
			mime, _, _ := strings.Cut(strings.ToLower(ct), ";")
			if mime == "" || strings.TrimSpace(mime) == "application/octet-stream" {
				buffer := bufio.NewReaderSize(resp.Body, 512)
				prefix, _ := buffer.Peek(512)
				reader = buffer
				if sniffed := http.DetectContentType(prefix); isImportMediaType(sniffed) {
					ct = sniffed
				}
			}
			if isImportMediaType(ct) {
				_ = resp.Body.Close()
				return nil, ct, finalURL, nil
			}
		}
		body, rErr := io.ReadAll(io.LimitReader(reader, limit+1))
		_ = resp.Body.Close()
		if rErr != nil {
			lastErr = rErr
			continue
		}
		if int64(len(body)) > limit {
			return nil, "", "", fmt.Errorf("response from %s exceeds size limit (%d bytes)", targetURL, limit)
		}
		return body, ct, finalURL, nil
	}
	if ctx.Err() != nil {
		return nil, "", "", ctx.Err()
	}
	return nil, "", "", apperr.Wrap(http.StatusBadGateway, "upstream_error", "source request failed after retries: "+lastErr.Error(), lastErr)
}

// ==================== Direct URLs / Remote CBZ / Gallery Webpage ====================

func resolveRef(baseURL, href string) string {
	href = strings.TrimSpace(href)
	if href == "" {
		return ""
	}
	base, err := url.Parse(baseURL)
	if err != nil {
		return href
	}
	ref, err := url.Parse(href)
	if err != nil {
		return href
	}
	return base.ResolveReference(ref).String()
}

func (c *Client) DownloadPage(ctx context.Context, asset PageAsset, extraHeaders map[string]string) (archive.InputPage, error) {
	hdr := copyHeaders(extraHeaders)
	for k, v := range asset.Headers {
		hdr[k] = v
	}
	raw, _, err := c.doGet(ctx, asset.URL, hdr, maxImageBytes)
	if err != nil {
		return archive.InputPage{}, err
	}
	pBytes, hash, w, h, err := archive.NormalizeToPNG(raw)
	if err != nil {
		return archive.InputPage{}, fmt.Errorf("decode %s: %w", asset.Filename, err)
	}
	name := asset.Filename
	if name == "" {
		name = filenameFromURL(asset.URL, asset.Index)
	}
	return archive.InputPage{
		Filename:   name,
		PNGBytes:   pBytes,
		Blake3Hash: hash,
		Width:      w,
		Height:     h,
	}, nil
}

func (c *Client) DownloadArchivePages(ctx context.Context, archiveURL string, extraHeaders map[string]string, maxPages int) ([]archive.InputPage, error) {
	raw, _, err := c.doGet(ctx, archiveURL, extraHeaders, maxDownloadBytes)
	if err != nil {
		return nil, err
	}
	zr, err := zip.NewReader(bytes.NewReader(raw), int64(len(raw)))
	if err != nil {
		return nil, fmt.Errorf("open remote archive: %w", err)
	}
	pages, err := archive.ReadZIPPages(ctx, zr, maxPages, maxImageBytes)
	if err != nil {
		return nil, err
	}
	if len(pages) == 0 {
		return nil, fmt.Errorf("remote archive contains no supported comic images")
	}
	return pages, nil
}

// StreamPages concurrently prefetches pages (up to prefetch workers ahead) and emits them in strict
// reading order so page 1 immediately enters translation while pages 2..N download in the background.
func (c *Client) StreamPages(
	ctx context.Context,
	assets []PageAsset,
	extraHeaders map[string]string,
	prefetch int,
	onDownloaded func(downloaded int, total int, filename string),
) <-chan StreamedPage {
	out := make(chan StreamedPage)
	if prefetch < 1 {
		prefetch = 3
	}
	window := min(prefetch, len(assets))
	go func() {
		defer close(out)
		results := make(chan StreamedPage, window)
		start := func(i int) {
			go func() {
				page, err := c.DownloadPage(ctx, assets[i], extraHeaders)
				if err != nil {
					page.Filename = firstNonEmpty(assets[i].Filename, filenameFromURL(assets[i].URL, i))
				}
				results <- StreamedPage{Index: i, Total: len(assets), Page: page, Err: err}
			}()
		}
		for i := range window {
			start(i)
		}
		pending := make(map[int]StreamedPage, window)
		downloaded := 0
		for next := 0; next < len(assets); {
			page, ready := pending[next]
			var emit chan<- StreamedPage
			if ready {
				emit = out
			}
			select {
			case <-ctx.Done():
				return
			case result := <-results:
				pending[result.Index] = result
				if result.Err == nil {
					downloaded++
					if onDownloaded != nil {
						onDownloaded(downloaded, len(assets), result.Page.Filename)
					}
				}
			case emit <- page:
				delete(pending, next)
				if i := next + window; i < len(assets) {
					start(i)
				}
				next++
			}
		}
	}()
	return out
}

// ProxyImage fetches an external thumbnail image for safe UI display (e.g., MangaDex covers).
func (c *Client) ProxyImage(ctx context.Context, imageURL string, headers map[string]string) ([]byte, string, error) {
	body, _, err := c.doGet(ctx, imageURL, headers, 8<<20)
	if err != nil {
		return nil, "", err
	}
	_, format, err := image.DecodeConfig(bytes.NewReader(body))
	if err != nil {
		return nil, "", apperr.New(http.StatusBadGateway, "invalid_cover", "the source did not return a supported cover image")
	}
	return body, "image/" + format, nil
}

func filenameFromURL(raw string, idx int) string {
	u, err := url.Parse(raw)
	if err == nil {
		base := path.Base(u.Path)
		if base != "" && base != "/" && base != "." && archive.IsSupportedImage(base) {
			return fmt.Sprintf("%03d_%s", idx+1, base)
		}
	}
	return fmt.Sprintf("%03d.png", idx+1)
}

func firstNonEmpty(vals ...string) string {
	for _, v := range vals {
		if strings.TrimSpace(v) != "" {
			return strings.TrimSpace(v)
		}
	}
	return ""
}

func copyHeaders(in map[string]string) map[string]string {
	out := make(map[string]string, len(in))
	for k, v := range in {
		out[k] = v
	}
	return out
}
