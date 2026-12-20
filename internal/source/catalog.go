package source

import (
	"bytes"
	"context"
	"encoding/json"
	"encoding/xml"
	"fmt"
	"net/url"
	"path"
	"sort"
	"strings"

	"prism-t/internal/archive"
)

// A catalog link can open another catalog, import a CBZ, or supply an image.
// An acquisition relation alone says nothing about whether Prism-T can decode it.
type catalogLink struct {
	Href  string        `json:"href" xml:"href,attr"`
	Type  string        `json:"type" xml:"type,attr"`
	Rel   relations     `json:"rel" xml:"-"`
	Title localizedText `json:"title" xml:"-"`
}

type relations []string

func (r *relations) UnmarshalJSON(data []byte) error {
	var one string
	if json.Unmarshal(data, &one) == nil {
		*r = strings.Fields(one)
		return nil
	}
	var many []string
	if err := json.Unmarshal(data, &many); err != nil {
		return err
	}
	*r = many
	return nil
}

func (r relations) has(want string) bool {
	for _, v := range r {
		if strings.EqualFold(v, want) {
			return true
		}
	}
	return false
}

type localizedText string

func (v *localizedText) UnmarshalJSON(data []byte) error {
	var s string
	if json.Unmarshal(data, &s) != nil {
		var languages map[string]string
		if err := json.Unmarshal(data, &languages); err != nil {
			return err
		}
		s = pickLocalized(languages)
	}
	*v = localizedText(strings.TrimSpace(s))
	return nil
}

type manifestChapter struct {
	ID         string   `json:"id"`
	Title      string   `json:"title"`
	ChapterNum string   `json:"chapter_num"`
	Language   string   `json:"language"`
	ArchiveURL string   `json:"archive_url"`
	URL        string   `json:"url"`
	Pages      []string `json:"pages"`
}
type manifestComic struct {
	ID            string            `json:"id"`
	Title         string            `json:"title"`
	Description   string            `json:"description"`
	CoverURL      string            `json:"cover_url"`
	URL           string            `json:"url"`
	FormatProfile string            `json:"format_profile"`
	Chapters      []manifestChapter `json:"chapters"`
}
type catalogMetadata struct {
	Title localizedText `json:"title"`
}
type publication struct {
	Metadata catalogMetadata `json:"metadata"`
	Links    []catalogLink   `json:"links"`
	Images   []catalogLink   `json:"images"`
}
type opdsCollection struct {
	Metadata     catalogMetadata `json:"metadata"`
	Navigation   []catalogLink   `json:"navigation"`
	Publications []publication   `json:"publications"`
	Links        []catalogLink   `json:"links"`
}
type jsonCatalog struct {
	opdsCollection
	Groups       []opdsCollection  `json:"groups"`
	Name         string            `json:"name"`
	Title        string            `json:"title"`
	Pages        []string          `json:"pages"`
	Comics       []manifestComic   `json:"comics"`
	Chapters     []manifestChapter `json:"chapters"`
	ReadingOrder []json.RawMessage `json:"readingOrder"`
	NextURL      string            `json:"next_url"`
}

func (c *Client) BrowseOPDSOrJSON(ctx context.Context, feedURL string, headers map[string]string) (BrowseResult, error) {
	body, ct, finalURL, err := c.doGetResolved(ctx, feedURL, headers, 16<<20)
	if err != nil {
		return BrowseResult{}, err
	}
	body = bytes.TrimSpace(bytes.TrimPrefix(body, []byte{0xef, 0xbb, 0xbf}))
	if bytes.HasPrefix(body, []byte("{")) || strings.Contains(strings.ToLower(ct), "json") {
		return parseJSONManifest(finalURL, body, nil)
	}
	return parseOPDSAtom(finalURL, body)
}

func catalogURL(base, href string) string {
	resolved := resolveRef(base, href)
	if _, err := ValidateHTTPURL(resolved); err != nil {
		return ""
	}
	return resolved
}

func catalogBase(parent, child string) string {
	if child == "" {
		return parent
	}
	return catalogURL(parent, child)
}

func manifestPages(base string, urls []string) ([]PageAsset, error) {
	pages := make([]PageAsset, 0, len(urls))
	for i, ref := range urls {
		address := catalogURL(base, ref)
		if address == "" {
			return nil, fmt.Errorf("manifest page %d has no HTTP image address", i+1)
		}
		pages = append(pages, PageAsset{Index: i, Filename: filenameFromURL(address, i), URL: address})
	}
	return pages, nil
}

func manifestChapters(base string, items []manifestChapter) ([]ChapterEntry, error) {
	chapters := make([]ChapterEntry, 0, len(items))
	for i, ch := range items {
		pages, err := manifestPages(base, ch.Pages)
		if err != nil {
			return nil, fmt.Errorf("chapter %d: %w", i+1, err)
		}
		row := ChapterEntry{ID: firstNonEmpty(ch.ID, fmt.Sprintf("ch_%d", i+1)), Title: firstNonEmpty(ch.Title, fmt.Sprintf("Chapter %d", i+1)),
			ChapterNum: ch.ChapterNum, Language: ch.Language, Pages: pages, PageCount: len(pages), ArchiveURL: catalogURL(base, ch.ArchiveURL), URL: catalogURL(base, ch.URL), SourceKind: "json_manifest"}
		if len(row.Pages) == 0 && row.ArchiveURL == "" && row.URL == "" {
			row.UnavailableReason = "This chapter has no page list, archive, or reader link."
		}
		chapters = append(chapters, row)
	}
	return chapters, nil
}

func parseJSONManifest(baseURL string, body []byte, _ map[string]string) (BrowseResult, error) {
	if res, ok, err := parseIIIFManifest(baseURL, body); ok {
		return res, err
	}
	var m jsonCatalog
	if err := json.Unmarshal(body, &m); err != nil {
		return BrowseResult{}, fmt.Errorf("parse JSON catalog: %w", err)
	}
	title := firstNonEmpty(m.Title, m.Name, string(m.Metadata.Title))
	if m.ReadingOrder != nil {
		refs := make([]string, 0, len(m.ReadingOrder))
		for i, entry := range m.ReadingOrder {
			var link catalogLink
			if json.Unmarshal(entry, &link) != nil {
				if err := json.Unmarshal(entry, &link.Href); err != nil {
					return BrowseResult{}, fmt.Errorf("invalid readingOrder item %d", i+1)
				}
			}
			if !isCatalogImage(link.Type, link.Href) {
				return BrowseResult{}, fmt.Errorf("readingOrder item %d is not a supported comic image", i+1)
			}
			refs = append(refs, link.Href)
		}
		pages, err := manifestPages(baseURL, refs)
		if err != nil {
			return BrowseResult{}, err
		}
		return BrowseResult{Kind: "pages", SourceKind: "opds", Title: title, Pages: pages}, nil
	}
	if m.Navigation == nil && m.Publications == nil && m.Groups == nil && m.Metadata.Title != "" && len(m.Links) > 0 && m.Comics == nil && m.Chapters == nil && m.Pages == nil {
		res := BrowseResult{Kind: "chapters", Title: title, SourceKind: "opds"}
		appendCatalogEntry(&res, baseURL, "", title, "", "", "", m.Links)
		if len(res.Comics) > 0 {
			res.Kind = "comics"
		}
		return res, nil
	}
	if m.Navigation != nil || m.Publications != nil || m.Groups != nil {
		res := BrowseResult{Kind: "comics", Title: title, SourceKind: "opds", NextURL: nextLink(baseURL, m.Links)}
		appendCollection(&res, baseURL, m.opdsCollection)
		for _, group := range m.Groups {
			appendCollection(&res, baseURL, group)
		}
		if len(res.Comics) == 0 && (len(res.Chapters) > 0 || m.Publications != nil) {
			res.Kind = "chapters"
		}
		return res, nil
	}
	if m.Comics == nil && m.Chapters == nil && m.Pages == nil {
		return BrowseResult{}, fmt.Errorf("this JSON document is not a comic catalog, chapter, or page manifest")
	}
	res := BrowseResult{SourceKind: "json_manifest", Title: title, NextURL: catalogURL(baseURL, m.NextURL)}
	chapters, err := manifestChapters(baseURL, m.Chapters)
	if err != nil {
		return BrowseResult{}, err
	}
	res.Chapters = chapters
	for i, co := range m.Comics {
		embedded, err := manifestChapters(baseURL, co.Chapters)
		if err != nil {
			return BrowseResult{}, err
		}
		row := ComicEntry{ID: firstNonEmpty(co.ID, fmt.Sprintf("comic_%d", i+1)), Title: firstNonEmpty(co.Title, fmt.Sprintf("Comic %d", i+1)), Description: co.Description, CoverURL: catalogURL(baseURL, co.CoverURL), SourceKind: "json_manifest", URL: catalogURL(baseURL, co.URL), FormatProfile: co.FormatProfile, Chapters: embedded}
		if len(embedded) == 0 && row.URL == "" {
			res.Chapters = append(res.Chapters, ChapterEntry{ID: row.ID, Title: row.Title, SourceKind: res.SourceKind, UnavailableReason: "This title has no chapters or catalog link."})
			continue
		}
		if len(m.Comics) == 1 && row.URL == "" && m.Chapters == nil && m.Pages == nil {
			res.Kind = "chapters"
			res.Title = row.Title
			res.Chapters = embedded
			return res, nil
		}
		res.Comics = append(res.Comics, row)
	}
	pages, err := manifestPages(baseURL, m.Pages)
	if err != nil {
		return BrowseResult{}, err
	}
	if len(pages) > 0 && (len(res.Comics) > 0 || len(res.Chapters) > 0) {
		res.Chapters = append(res.Chapters, ChapterEntry{Title: firstNonEmpty(title, "Pages"), Pages: pages, PageCount: len(pages), SourceKind: res.SourceKind})
	} else {
		res.Pages = pages
	}
	switch {
	case len(res.Comics) > 0:
		res.Kind = "comics"
	case len(res.Chapters) > 0:
		res.Kind = "chapters"
	case m.Pages != nil:
		res.Kind = "pages"
	case m.Chapters != nil:
		res.Kind = "chapters"
	default:
		res.Kind = "comics"
	}
	return res, nil
}

type atomLink struct {
	Rel  string `xml:"rel,attr"`
	Href string `xml:"href,attr"`
	Type string `xml:"type,attr"`
	Base string `xml:"http://www.w3.org/XML/1998/namespace base,attr"`
}
type atomEntry struct {
	ID      string     `xml:"id"`
	Title   string     `xml:"title"`
	Summary string     `xml:"summary"`
	Content string     `xml:"content"`
	Updated string     `xml:"updated"`
	Base    string     `xml:"http://www.w3.org/XML/1998/namespace base,attr"`
	Links   []atomLink `xml:"link"`
}
type atomFeed struct {
	XMLName xml.Name
	Base    string      `xml:"http://www.w3.org/XML/1998/namespace base,attr"`
	Title   string      `xml:"title"`
	Links   []atomLink  `xml:"link"`
	Entries []atomEntry `xml:"entry"`
}

func atomLinks(base string, in []atomLink) []catalogLink {
	out := make([]catalogLink, 0, len(in))
	for _, l := range in {
		out = append(out, catalogLink{Rel: strings.Fields(l.Rel), Type: l.Type, Href: catalogURL(catalogBase(base, l.Base), l.Href)})
	}
	return out
}

func nextLink(base string, links []catalogLink) string {
	for _, l := range links {
		if l.Rel.has("next") {
			return catalogURL(base, l.Href)
		}
	}
	return ""
}

func catalogPath(address string) string {
	u, err := url.Parse(address)
	if err != nil {
		return ""
	}
	return u.Path
}

func isCatalogImage(typ, address string) bool {
	return isPageMediaType(typ) || ((typ == "" || mediaType(typ) == "application/octet-stream") && archive.IsSupportedImage(catalogPath(address)))
}

func isCatalogArchive(typ, address string) bool {
	if isArchiveMediaType(typ) {
		return true
	}
	if typ != "" && mediaType(typ) != "application/octet-stream" {
		return false
	}
	ext := strings.ToLower(path.Ext(catalogPath(address)))
	return ext == ".cbz" || ext == ".zip"
}

func appendCatalogEntry(res *BrowseResult, base, id, title, desc, updated, cover string, links []catalogLink) {
	ch := ChapterEntry{ID: id, Title: title, SourceKind: "opds", PublishAt: updated}
	nav := ""
	for _, l := range links {
		href := catalogURL(base, l.Href)
		if href == "" {
			continue
		}
		typ := mediaType(l.Type)
		if l.Rel.has("http://opds-spec.org/image") || l.Rel.has("http://opds-spec.org/image/thumbnail") {
			if cover == "" {
				cover = href
			}
			continue
		}
		acquisition := l.Rel.has("http://opds-spec.org/acquisition") || l.Rel.has("http://opds-spec.org/acquisition/open-access")
		if acquisition || len(l.Rel) == 0 {
			switch {
			case isCatalogArchive(typ, href):
				if ch.ArchiveURL == "" {
					ch.ArchiveURL = href
				}
			case acquisition && isCatalogImage(typ, href):
				if len(ch.Pages) == 0 {
					ch.Pages = []PageAsset{{Filename: filenameFromURL(href, 0), URL: href}}
					ch.PageCount = 1
				}
			case acquisition && (typ == "application/divina+json" || typ == "application/webpub+json"):
				if ch.URL == "" {
					ch.URL = href
				}
			}
		}
		if nav == "" && href != base && !l.Rel.has("self") && (typ == "application/atom+xml" || typ == "application/opds+json" || typ == "application/opds-publication+json" || l.Rel.has("subsection")) {
			nav = href
		}
	}
	switch {
	case ch.ArchiveURL != "" || len(ch.Pages) > 0 || ch.URL != "":
		res.Chapters = append(res.Chapters, ch)
	case nav != "":
		res.Comics = append(res.Comics, ComicEntry{ID: id, Title: title, Description: desc, CoverURL: cover, SourceKind: "opds", URL: nav})
	default:
		ch.UnavailableReason = "This catalog entry has no supported comic acquisition or navigation link."
		res.Chapters = append(res.Chapters, ch)
	}
}

func appendCollection(res *BrowseResult, base string, group opdsCollection) {
	for _, item := range group.Navigation {
		href := catalogURL(base, item.Href)
		if href == "" {
			res.Chapters = append(res.Chapters, ChapterEntry{Title: firstNonEmpty(string(item.Title), "Catalog"), SourceKind: "opds", UnavailableReason: "Invalid catalog navigation address."})
			continue
		}
		res.Comics = append(res.Comics, ComicEntry{ID: href, Title: firstNonEmpty(string(item.Title), href), SourceKind: "opds", URL: href})
	}
	for _, book := range group.Publications {
		cover := ""
		if len(book.Images) > 0 {
			cover = catalogURL(base, book.Images[0].Href)
		}
		appendCatalogEntry(res, base, "", firstNonEmpty(string(book.Metadata.Title), "Publication"), "", "", cover, book.Links)
	}
}

func parseOPDSAtom(baseURL string, body []byte) (BrowseResult, error) {
	var feed atomFeed
	if err := xml.Unmarshal(body, &feed); err != nil {
		return BrowseResult{}, fmt.Errorf("parse OPDS Atom feed: %w", err)
	}
	switch feed.XMLName.Local {
	case "feed":
	case "entry":
		var entry atomEntry
		if err := xml.Unmarshal(body, &entry); err != nil {
			return BrowseResult{}, fmt.Errorf("parse OPDS Atom publication: %w", err)
		}
		feed.Base = ""
		feed.Entries = []atomEntry{entry}
	default:
		return BrowseResult{}, fmt.Errorf("expected an OPDS Atom feed or entry, received <%s>", feed.XMLName.Local)
	}
	base := catalogBase(baseURL, feed.Base)
	res := BrowseResult{Kind: "comics", Title: strings.TrimSpace(feed.Title), SourceKind: "opds", NextURL: nextLink(base, atomLinks(base, feed.Links))}
	for i, e := range feed.Entries {
		b := catalogBase(base, e.Base)
		appendCatalogEntry(&res, b, firstNonEmpty(e.ID, fmt.Sprintf("opds_%d", i+1)), firstNonEmpty(strings.TrimSpace(e.Title), fmt.Sprintf("Entry %d", i+1)), strings.TrimSpace(firstNonEmpty(e.Summary, e.Content)), e.Updated, "", atomLinks(b, e.Links))
	}
	if len(res.Comics) == 0 && len(res.Chapters) > 0 {
		res.Kind = "chapters"
	}
	return res, nil
}

func pickLocalized(m map[string]string) string {
	for _, k := range []string{"zh", "zh-hk", "ja", "en", "ja-ro", "ko"} {
		if v := strings.TrimSpace(m[k]); v != "" {
			return v
		}
	}
	keys := make([]string, 0, len(m))
	for key := range m {
		keys = append(keys, key)
	}
	sort.Strings(keys)
	for _, key := range keys {
		if v := strings.TrimSpace(m[key]); v != "" {
			return v
		}
	}
	return ""
}
