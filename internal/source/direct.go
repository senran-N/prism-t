package source

import (
	"bytes"
	"context"
	"fmt"
	"mime"
	"net/http"
	"net/url"
	"path"
	"strings"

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
	doc, err := html.Parse(bytes.NewReader(body))
	if err != nil {
		return BrowseResult{}, err
	}
	res := BrowseResult{Kind: "pages", SourceKind: "direct_gallery"}
	ref := *pageURL
	ref.User, ref.Fragment, ref.RawQuery = nil, "", ""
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
