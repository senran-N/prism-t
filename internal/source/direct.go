package source

import (
	"bytes"
	"context"
	"encoding/json"
	"fmt"
	"io"
	"mime"
	"net/http"
	"net/url"
	"path"
	"strconv"
	"strings"
	"time"

	"golang.org/x/net/html"
	"prism-t/internal/apperr"
	"prism-t/internal/archive"
)

func mediaType(value string) string {
	typ, _, err := mime.ParseMediaType(value)
	if err != nil {
		return ""
	}
	return typ
}

func isPageMediaType(value string) bool {
	switch mediaType(value) {
	case "image/png", "image/jpeg", "image/webp", "image/gif", "image/avif", "image/bmp", "image/x-ms-bmp":
		return true
	}
	return false
}

func isArchiveMediaType(value string) bool {
	switch mediaType(value) {
	case "application/zip", "application/x-zip-compressed", "application/vnd.comicbook+zip", "application/x-cbz":
		return true
	}
	return false
}

func isImportMediaType(value string) bool { return isPageMediaType(value) || isArchiveMediaType(value) }

func (c *Client) ResolveDirectInput(ctx context.Context, input string, headers map[string]string) (BrowseResult, error) {
	return c.BrowseDirect(ctx, input, headers, BrowseOptions{})
}

func (c *Client) BrowseDirect(ctx context.Context, input string, headers map[string]string, opts BrowseOptions) (BrowseResult, error) {
	var links []*url.URL
	for _, line := range strings.Split(strings.TrimSpace(input), "\n") {
		line = strings.TrimSpace(line)
		if line == "" || strings.HasPrefix(line, "#") {
			continue
		}
		u, err := ValidateHTTPURL(line)
		if err != nil {
			return BrowseResult{}, apperr.Wrap(400, "invalid_request", "请输入完整的 HTTP 或 HTTPS 链接", err)
		}
		links = append(links, u)
	}
	if len(links) == 0 {
		return BrowseResult{}, apperr.New(400, "invalid_request", "请输入漫画阅读页、图书目录、图片或 CBZ 的链接")
	}
	if len(links) > 1 {
		result := BrowseResult{Kind: "pages", SourceKind: "direct_urls", Title: fmt.Sprintf("在线图集 (%d 页)", len(links))}
		for i, u := range links {
			result.Pages = append(result.Pages, PageAsset{Index: i, Filename: filenameFromURL(u.String(), i), URL: u.String()})
		}
		return result, nil
	}
	u := links[0]
	address := u.String()
	if isMangaDexHome(u) || ExtractMangaDexChapterID(address) != "" || ExtractMangaDexTitleID(address) != "" {
		return c.BrowseMangaDex(ctx, address, opts)
	}
	host := strings.ToLower(u.Hostname())
	if host == "xkcd.com" || host == "www.xkcd.com" {
		if strings.Trim(u.Path, "/") == "archive" {
			body, _, err := c.doGet(ctx, "https://xkcd.com/archive/", nil, 8<<20)
			if err != nil {
				return BrowseResult{}, err
			}
			return xkcdChapters(body, opts.Offset)
		}
		return c.browseXKCD(ctx, u)
	}
	if host == "dl.ndl.go.jp" && strings.HasPrefix(u.Path, "/pid/") {
		id := strings.Trim(strings.TrimPrefix(u.Path, "/pid/"), "/")
		if _, err := strconv.ParseUint(id, 10, 64); err == nil {
			return c.BrowseOPDSOrJSON(ctx, "https://dl.ndl.go.jp/api/iiif/"+id+"/manifest.json", headers)
		}
	}
	ext := strings.ToLower(path.Ext(u.Path))
	title := strings.TrimSuffix(path.Base(u.Path), path.Ext(u.Path))
	if ext == ".zip" || ext == ".cbz" {
		return BrowseResult{Kind: "archive", Title: title, SourceKind: "direct_archive", ArchiveURL: address}, nil
	}
	if archive.IsSupportedImage(u.Path) {
		return singleImage(address, title), nil
	}
	body, ct, finalURL, err := c.getSource(ctx, address, headers, 16<<20, true)
	if err != nil {
		return BrowseResult{}, err
	}
	if isPageMediaType(ct) {
		return singleImage(address, filenameFromURL(finalURL, 0)), nil
	}
	if isArchiveMediaType(ct) {
		return BrowseResult{Kind: "archive", Title: title, SourceKind: "direct_archive", ArchiveURL: address}, nil
	}
	body = bytes.TrimSpace(body)
	switch {
	case bytes.HasPrefix(body, []byte("{")) || strings.Contains(mediaType(ct), "json"):
		return parseJSONManifest(finalURL, body, nil)
	case strings.Contains(mediaType(ct), "xml") || bytes.HasPrefix(body, []byte("<?xml")) || bytes.HasPrefix(body, []byte("<feed")):
		return parseOPDSAtom(finalURL, body)
	default:
		pageURL, err := ValidateHTTPURL(finalURL)
		if err != nil {
			return BrowseResult{}, err
		}
		return parseHTMLGallery(pageURL, body, nil)
	}
}

func singleImage(address, title string) BrowseResult {
	return BrowseResult{Kind: "pages", SourceKind: "direct_urls", Title: title, Pages: []PageAsset{{Filename: filenameFromURL(address, 0), URL: address}}}
}

// The official archive lists numbered comic links with a publication date, newest first.
func xkcdChapters(body []byte, offset int) (BrowseResult, error) {
	if offset < 0 {
		return BrowseResult{}, apperr.New(400, "invalid_request", "offset must be non-negative")
	}
	const pageSize = 24
	res := BrowseResult{Kind: "chapters", SourceKind: "xkcd", WorkTitle: "xkcd", Title: "xkcd"}
	parser := html.NewTokenizer(bytes.NewReader(body))
	seen := make(map[int]bool)
	var link ChapterEntry
	var title strings.Builder
	for {
		switch parser.Next() {
		case html.ErrorToken:
			if err := parser.Err(); err != io.EOF {
				return BrowseResult{}, err
			}
			if len(seen) == 0 {
				return BrowseResult{}, apperr.New(502, "upstream_error", "xkcd 目录没有返回话数")
			}
			return res, nil
		case html.StartTagToken:
			t := parser.Token()
			if t.Data != "a" {
				continue
			}
			link = ChapterEntry{}
			title.Reset()
			n := html.Node{Attr: t.Attr}
			href, day := attr(&n, "href"), attr(&n, "title")
			number := strings.Trim(href, "/")
			id, err := strconv.Atoi(number)
			if err != nil || id < 1 || href != "/"+strconv.Itoa(id)+"/" || seen[id] {
				continue
			}
			published, err := time.Parse("2006-1-2", day)
			if err != nil {
				continue
			}
			seen[id] = true
			if len(seen) <= offset {
				continue
			}
			if len(res.Chapters) == pageSize {
				res.NextOffset = offset + len(res.Chapters)
				return res, nil
			}
			link = ChapterEntry{ID: number, ChapterNum: number, Language: "en", SourceKind: "xkcd", URL: "https://xkcd.com" + href, PublishAt: published.Format(time.DateOnly)}
		case html.TextToken:
			if link.ID != "" {
				title.Write(parser.Text())
			}
		case html.EndTagToken:
			if link.ID != "" && parser.Token().Data == "a" {
				link.Title = "#" + link.ID + " " + strings.TrimSpace(title.String())
				res.Chapters = append(res.Chapters, link)
				link = ChapterEntry{}
			}
		}
	}
}

func (c *Client) browseXKCD(ctx context.Context, u *url.URL) (BrowseResult, error) {
	number := strings.Trim(strings.TrimSuffix(u.Path, "/info.0.json"), "/")
	if number != "" {
		id, err := strconv.Atoi(number)
		if err != nil || id <= 0 {
			return BrowseResult{}, apperr.New(422, "unsupported_source", "请提供 xkcd 首页或带话号的阅读链接")
		}
	}
	api := "https://xkcd.com" + path.Join("/", number, "info.0.json")
	b, _, err := c.doGet(ctx, api, nil, 1<<20)
	if err != nil {
		return BrowseResult{}, err
	}
	var comic struct {
		Num   int
		Title string
		Img   string
	}
	if err = json.Unmarshal(b, &comic); err != nil || comic.Num <= 0 || comic.Title == "" {
		return BrowseResult{}, apperr.New(502, "upstream_error", "xkcd 未返回有效的漫画信息")
	}
	if _, err := ValidateHTTPURL(comic.Img); err != nil {
		return BrowseResult{}, apperr.New(422, "unsupported_source", "这话 xkcd 没有可导入的静态图像")
	}
	chapter := fmt.Sprintf("#%d %s", comic.Num, comic.Title)
	result := singleImage(comic.Img, "xkcd "+chapter)
	result.SourceKind, result.WorkTitle, result.ChapterTitle = "xkcd", "xkcd", chapter
	return result, nil
}

func attr(n *html.Node, key string) string {
	for _, a := range n.Attr {
		if a.Key == key {
			return strings.TrimSpace(a.Val)
		}
	}
	return ""
}

func readerContainer(n *html.Node) bool {
	for _, v := range strings.Fields(attr(n, "id") + " " + attr(n, "class")) {
		switch strings.ToLower(v) {
		case "comic", "comic-pages", "comic-page", "comic-image", "reader-pages", "readerarea", "reading-content", "wp-manga-chapter-img":
			return true
		}
	}
	return false
}

func parseHTMLGallery(pageURL *url.URL, body []byte, _ map[string]string) (BrowseResult, error) {
	host := strings.ToLower(pageURL.Hostname())
	webtoon := host == "webtoons.com" || host == "www.webtoons.com" || host == "m.webtoons.com"
	if webtoon && (!strings.HasSuffix(strings.TrimSuffix(pageURL.Path, "/"), "/viewer") || !pageURL.Query().Has("episode_no")) {
		return BrowseResult{}, apperr.New(422, "unsupported_source", "请在 WEBTOON 打开具体话数，再粘贴阅读页链接")
	}
	doc, err := html.Parse(bytes.NewReader(body))
	if err != nil {
		return BrowseResult{}, err
	}
	res := BrowseResult{Kind: "pages", SourceKind: "direct_gallery"}
	if webtoon {
		res.SourceKind = "webtoon"
	}
	ref := *pageURL
	ref.User, ref.Fragment, ref.RawQuery = nil, "", ""
	if webtoon {
		values := url.Values{}
		for _, key := range []string{"episode_no", "title_no"} {
			if v := pageURL.Query().Get(key); v != "" {
				values.Set(key, v)
			}
		}
		ref.RawQuery = values.Encode()
	}
	seen := map[string]bool{}
	var title, ogTitle string
	var visit func(*html.Node, bool)
	visit = func(n *html.Node, inReader bool) {
		if n.Type == html.ElementNode {
			switch n.Data {
			case "aside", "nav", "footer", "script", "noscript", "template":
				return
			case "meta":
				if attr(n, "property") == "og:title" {
					ogTitle = attr(n, "content")
				}
			case "title":
				if n.FirstChild != nil && n.FirstChild.Type == html.TextNode {
					title = strings.TrimSpace(n.FirstChild.Data)
				}
			}
			inReader = inReader || readerContainer(n)
			if n.Data == "img" {
				link := firstNonEmpty(attr(n, "data-src"), attr(n, "data-original"), attr(n, "data-url"), attr(n, "src"))
				if webtoon {
					inReader = false
					for _, v := range strings.Fields(attr(n, "class")) {
						if v == "_images" {
							inReader = true
							break
						}
					}
					link = attr(n, "data-url")
				}
				address := resolveRef(pageURL.String(), link)
				u, err := ValidateHTTPURL(address)
				if inReader && link != "" && err == nil && !seen[address] && !strings.EqualFold(path.Ext(u.Path), ".svg") {
					seen[address] = true
					i := len(res.Pages)
					res.Pages = append(res.Pages, PageAsset{Index: i, Filename: filenameFromURL(address, i), URL: address, Headers: map[string]string{"Referer": ref.String()}})
				}
			}
		}
		for child := n.FirstChild; child != nil; child = child.NextSibling {
			visit(child, inReader)
		}
	}
	visit(doc, false)
	if len(res.Pages) == 0 {
		return BrowseResult{}, apperr.New(http.StatusUnprocessableEntity, "unsupported_source", "未找到可读取的漫画正文。请粘贴具体话数的阅读页、图片、CBZ 或目录清单链接。")
	}
	res.Title = firstNonEmpty(ogTitle, title, pageURL.Host)
	return res, nil
}
