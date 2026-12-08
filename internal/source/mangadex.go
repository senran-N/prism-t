package source

import (
	"context"
	"encoding/json"
	"fmt"
	"net/http"
	"net/url"
	"path/filepath"
	"regexp"
	"sort"
	"strconv"
	"strings"

	"prism-t/internal/apperr"
)

var reUUID = regexp.MustCompile(`^[0-9a-fA-F]{8}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{4}-[0-9a-fA-F]{12}$`)

func mangaDexID(input, kind string) string {
	u, err := url.Parse(strings.TrimSpace(input))
	if err != nil || (u.Scheme != "https" && u.Scheme != "http") || (!strings.EqualFold(u.Hostname(), "mangadex.org") && !strings.EqualFold(u.Hostname(), "www.mangadex.org")) {
		return ""
	}
	parts := strings.Split(strings.Trim(u.Path, "/"), "/")
	if len(parts) >= 2 && parts[0] == kind && reUUID.MatchString(parts[1]) {
		return parts[1]
	}
	return ""
}

func ExtractMangaDexTitleID(input string) string { return mangaDexID(input, "title") }

func ExtractMangaDexChapterID(input string) string { return mangaDexID(input, "chapter") }

func isMangaDexHome(u *url.URL) bool {
	if (u.Scheme != "https" && u.Scheme != "http") || (u.Path != "/" && u.Path != "") {
		return false
	}
	switch strings.ToLower(u.Hostname()) {
	case "mangadex.org", "www.mangadex.org", "api.mangadex.org":
		return true
	}
	return false
}

func nextOffset(offset, returned, total int) int {
	next := offset + returned
	// MangaDex v5's offset+limit window ends at 10000.
	if returned > 0 && next < total && next < 10000 {
		return next
	}
	return 0
}

func pageQuery(opts BrowseOptions, defaultLimit, maxLimit int) (url.Values, error) {
	if opts.Offset < 0 || opts.Offset >= 10000 {
		return nil, apperr.New(http.StatusBadRequest, "invalid_request", "MangaDex offset must be in [0,10000)")
	}
	limit := opts.Limit
	if limit <= 0 || limit > maxLimit {
		limit = defaultLimit
	}
	return url.Values{"offset": {strconv.Itoa(opts.Offset)}, "limit": {strconv.Itoa(min(limit, 10000-opts.Offset))}, "contentRating[]": {"safe", "suggestive"}}, nil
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

func (c *Client) SearchMangaDex(ctx context.Context, query string, limit int) (BrowseResult, error) {
	return c.BrowseMangaDex(ctx, query, BrowseOptions{Limit: limit})
}

func (c *Client) BrowseMangaDex(ctx context.Context, query string, opts BrowseOptions) (BrowseResult, error) {
	query = strings.TrimSpace(query)
	if cid := ExtractMangaDexChapterID(query); cid != "" {
		return c.browseMangaDexChapter(ctx, cid, opts.DataSaver)
	}
	if tid := ExtractMangaDexTitleID(query); tid != "" {
		return c.BrowseMangaDexChapters(ctx, tid, opts)
	}
	if reUUID.MatchString(query) {
		return c.BrowseMangaDexChapters(ctx, query, opts)
	}
	if strings.Contains(query, "://") {
		u, err := url.Parse(query)
		if err != nil || !isMangaDexHome(u) {
			return BrowseResult{}, apperr.New(http.StatusBadRequest, "invalid_request", "Enter a manga title or a MangaDex title/chapter link")
		}
		query = ""
	}
	q, err := pageQuery(opts, 12, 100)
	if err != nil {
		return BrowseResult{}, err
	}
	q.Set("includes[]", "cover_art")
	if query != "" {
		q.Set("title", query)
		q.Set("order[relevance]", "desc")
	} else {
		q.Set("order[followedCount]", "desc")
	}
	if lang := strings.TrimSpace(opts.Language); lang != "" {
		q.Set("availableTranslatedLanguage[]", lang)
	}
	u := c.mdBase() + "/manga?" + q.Encode()
	raw, _, err := c.doGet(ctx, u, nil, 8<<20)
	if err != nil {
		return BrowseResult{}, err
	}
	var payload struct {
		Total int `json:"total"`
		Data  []struct {
			ID         string `json:"id"`
			Attributes struct {
				Title                        map[string]string `json:"title"`
				Description                  map[string]string `json:"description"`
				OriginalLanguage             string            `json:"originalLanguage"`
				AvailableTranslatedLanguages []string          `json:"availableTranslatedLanguages"`
				Tags                         []struct {
					Attributes struct {
						Name map[string]string `json:"name"`
					} `json:"attributes"`
				} `json:"tags"`
			} `json:"attributes"`
			Relationships []struct {
				Type       string `json:"type"`
				Attributes struct {
					FileName string `json:"fileName"`
				} `json:"attributes"`
			} `json:"relationships"`
		} `json:"data"`
	}
	if err := json.Unmarshal(raw, &payload); err != nil {
		return BrowseResult{}, fmt.Errorf("parse MangaDex search: %w", err)
	}
	comics := make([]ComicEntry, 0, len(payload.Data))
	for _, item := range payload.Data {
		title := pickLocalized(item.Attributes.Title)
		if title == "" {
			title = item.ID
		}
		coverURL := ""
		for _, rel := range item.Relationships {
			if rel.Type == "cover_art" && rel.Attributes.FileName != "" {
				coverURL = fmt.Sprintf("https://uploads.mangadex.org/covers/%s/%s.256.jpg", item.ID, rel.Attributes.FileName)
				break
			}
		}
		profile := "manga_rtl"
		if item.Attributes.OriginalLanguage == "ko" {
			profile = "webtoon_vertical"
		} else if item.Attributes.OriginalLanguage == "en" {
			profile = "comic_ltr"
		}
		var tags []string
		for _, t := range item.Attributes.Tags {
			if name := pickLocalized(t.Attributes.Name); name != "" {
				tags = append(tags, name)
			}
			if len(tags) >= 4 {
				break
			}
		}
		desc := pickLocalized(item.Attributes.Description)
		if len([]rune(desc)) > 140 {
			desc = string([]rune(desc)[:140]) + "…"
		}
		comics = append(comics, ComicEntry{
			ID:            item.ID,
			Title:         title,
			Description:   desc,
			CoverURL:      coverURL,
			SourceKind:    "mangadex",
			URL:           "https://mangadex.org/title/" + item.ID,
			FormatProfile: profile,
			Languages:     item.Attributes.AvailableTranslatedLanguages,
			Tags:          tags,
		})
	}
	return BrowseResult{
		Kind:       "comics",
		Title:      "MangaDex",
		SourceKind: "mangadex",
		Comics:     comics,
		NextOffset: nextOffset(opts.Offset, len(payload.Data), payload.Total),
	}, nil
}

func (c *Client) ListMangaDexChapters(ctx context.Context, mangaIDOrURL, lang string) (BrowseResult, error) {
	return c.BrowseMangaDexChapters(ctx, mangaIDOrURL, BrowseOptions{Language: lang})
}

func (c *Client) BrowseMangaDexChapters(ctx context.Context, mangaIDOrURL string, opts BrowseOptions) (BrowseResult, error) {
	id := strings.TrimSpace(mangaIDOrURL)
	if extracted := ExtractMangaDexTitleID(id); extracted != "" {
		id = extracted
	}
	if !reUUID.MatchString(id) {
		return BrowseResult{}, apperr.New(http.StatusBadRequest, "invalid_request", "Invalid MangaDex manga ID")
	}
	q, err := pageQuery(opts, 96, 500)
	if err != nil {
		return BrowseResult{}, err
	}
	q.Set("order[volume]", "asc")
	q.Set("order[chapter]", "asc")
	q.Set("includes[]", "manga")
	if lang := strings.TrimSpace(opts.Language); lang != "" {
		q.Set("translatedLanguage[]", lang)
	}
	u := c.mdBase() + "/manga/" + id + "/feed?" + q.Encode()
	raw, _, err := c.doGet(ctx, u, nil, 8<<20)
	if err != nil {
		return BrowseResult{}, err
	}
	var payload struct {
		Total int               `json:"total"`
		Data  []mangaDexChapter `json:"data"`
	}
	if err := json.Unmarshal(raw, &payload); err != nil {
		return BrowseResult{}, fmt.Errorf("parse MangaDex feed: %w", err)
	}
	chapters := make([]ChapterEntry, 0, len(payload.Data))
	title := ""
	for _, ch := range payload.Data {
		chapters = append(chapters, ch.entry())
		if title == "" {
			title = ch.mangaTitle()
		}
	}
	if title == "" {
		title = "MangaDex " + id[:8]
	}
	return BrowseResult{
		Kind:       "chapters",
		Title:      title,
		SourceKind: "mangadex",
		Chapters:   chapters,
		NextOffset: nextOffset(opts.Offset, len(payload.Data), payload.Total),
	}, nil
}

type mangaDexChapter struct {
	ID         string `json:"id"`
	Attributes struct {
		Title              string `json:"title"`
		Chapter            string `json:"chapter"`
		Volume             string `json:"volume"`
		TranslatedLanguage string `json:"translatedLanguage"`
		Pages              int    `json:"pages"`
		PublishAt          string `json:"publishAt"`
		ExternalURL        string `json:"externalUrl"`
	} `json:"attributes"`
	Relationships []struct {
		Type       string `json:"type"`
		Attributes struct {
			Title map[string]string `json:"title"`
		} `json:"attributes"`
	} `json:"relationships"`
}

func (c mangaDexChapter) mangaTitle() string {
	for _, rel := range c.Relationships {
		if rel.Type == "manga" {
			return pickLocalized(rel.Attributes.Title)
		}
	}
	return ""
}

func (c mangaDexChapter) entry() ChapterEntry {
	a := c.Attributes
	label := strings.TrimSpace(a.Title)
	if n := strings.TrimSpace(a.Chapter); n != "" {
		label = strings.TrimSpace("Ch." + n + " " + label)
	}
	if label == "" {
		label = "Oneshot"
	}
	ch := ChapterEntry{ID: c.ID, Title: label, ChapterNum: a.Chapter, Volume: a.Volume, Language: a.TranslatedLanguage, PageCount: a.Pages, SourceKind: "mangadex", URL: "https://mangadex.org/chapter/" + c.ID, PublishAt: a.PublishAt}
	switch {
	case a.ExternalURL != "":
		ch.UnavailableReason = "This chapter is hosted on an external publisher site."
	case a.Pages <= 0:
		ch.UnavailableReason = "MangaDex has no downloadable pages for this chapter."
	}
	return ch
}

func (c *Client) browseMangaDexChapter(ctx context.Context, id string, dataSaver bool) (BrowseResult, error) {
	raw, _, err := c.doGet(ctx, c.mdBase()+"/chapter/"+id+"?includes%5B%5D=manga", nil, 2<<20)
	if err != nil {
		return BrowseResult{}, err
	}
	var payload struct {
		Data mangaDexChapter `json:"data"`
	}
	if err := json.Unmarshal(raw, &payload); err != nil {
		return BrowseResult{}, fmt.Errorf("parse MangaDex chapter: %w", err)
	}
	ch := payload.Data.entry()
	if ch.UnavailableReason != "" {
		return BrowseResult{}, apperr.New(http.StatusUnprocessableEntity, "chapter_unavailable", ch.UnavailableReason)
	}
	pages, err := c.ResolveMangaDexChapterPages(ctx, id, dataSaver)
	if err != nil {
		return BrowseResult{}, err
	}
	return BrowseResult{Kind: "pages", Title: ch.Title, WorkTitle: payload.Data.mangaTitle(), ChapterTitle: ch.Title, MangaDexChapterID: id, SourceKind: "mangadex", Pages: pages}, nil
}

func (c *Client) ResolveMangaDexChapterPages(ctx context.Context, chapterIDOrURL string, dataSaver bool) ([]PageAsset, error) {
	id := strings.TrimSpace(chapterIDOrURL)
	if extracted := ExtractMangaDexChapterID(id); extracted != "" {
		id = extracted
	}
	if !reUUID.MatchString(id) {
		return nil, apperr.New(http.StatusBadRequest, "invalid_request", "Invalid MangaDex chapter ID")
	}
	u := fmt.Sprintf("%s/at-home/server/%s", c.mdBase(), id)
	raw, _, err := c.doGet(ctx, u, nil, 4<<20)
	if err != nil {
		return nil, err
	}
	var payload struct {
		BaseURL string `json:"baseUrl"`
		Chapter struct {
			Hash      string   `json:"hash"`
			Data      []string `json:"data"`
			DataSaver []string `json:"dataSaver"`
		} `json:"chapter"`
	}
	if err := json.Unmarshal(raw, &payload); err != nil {
		return nil, fmt.Errorf("parse MangaDex at-home: %w", err)
	}
	files := payload.Chapter.Data
	mode := "data"
	if dataSaver && len(payload.Chapter.DataSaver) > 0 {
		files = payload.Chapter.DataSaver
		mode = "data-saver"
	}
	if len(files) == 0 {
		return nil, apperr.New(http.StatusUnprocessableEntity, "chapter_unavailable", "MangaDex has no downloadable pages for this chapter.")
	}
	base := strings.TrimRight(payload.BaseURL, "/")
	if _, err := ValidateHTTPURL(base); err != nil || payload.Chapter.Hash == "" {
		return nil, fmt.Errorf("MangaDex returned an incomplete image server address or chapter hash")
	}
	pages := make([]PageAsset, 0, len(files))
	for i, fn := range files {
		ext := filepath.Ext(fn)
		if ext == "" {
			ext = ".jpg"
		}
		pages = append(pages, PageAsset{
			Index:    i,
			Filename: fmt.Sprintf("%03d%s", i+1, ext),
			URL:      fmt.Sprintf("%s/%s/%s/%s", base, mode, payload.Chapter.Hash, fn),
		})
	}
	return pages, nil
}
