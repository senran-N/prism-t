package source

import (
	"context"
	"encoding/json"
	"errors"
	"fmt"
	"io"
	"net/http"
	"net/url"
	"os"
	"path/filepath"
	"strings"
	"time"
	"unicode/utf8"

	"github.com/andybalholm/cascadia"
	"github.com/fastschema/qjs"
	"golang.org/x/net/html"
)

// A plugin has no persisted JS heap. Only its declared origins and script are stored.
// Reading metadata never runs code or makes a network request.
type Plugin struct {
	Name, BaseURL, Profile, Script string
	Origins                        []*url.URL
}

type PluginRequest struct {
	Action   string `json:"action"`
	ID       string `json:"id"`
	Query    string `json:"query"`
	Language string `json:"language"`
	Offset   int    `json:"offset"`
}

func ParsePlugin(script string) (*Plugin, error) {
	if len(script) > 256<<10 || !utf8.ValidString(script) {
		return nil, errors.New("plugin must be UTF-8 JavaScript up to 256 KiB")
	}
	p := &Plugin{Script: script, Profile: "auto"}
	for line := range strings.Lines(strings.TrimPrefix(script, "\ufeff")) {
		line = strings.TrimSpace(line)
		if line == "" {
			continue
		}
		if !strings.HasPrefix(line, "//") {
			break
		}
		key, value, _ := strings.Cut(strings.TrimSpace(line[2:]), " ")
		value = strings.TrimSpace(value)
		switch key {
		case "@name":
			p.Name = value
		case "@profile":
			p.Profile = value
		case "@origin":
			u, err := ValidateHTTPURL(value)
			if err != nil || len(value) > 512 || u.User != nil || u.Scheme != "https" || u.RawQuery != "" || u.ForceQuery || u.Fragment != "" || (u.Path != "" && u.Path != "/") || len(p.Origins) >= 12 {
				return nil, errors.New("@origin requires an HTTPS origin without credentials, path or query (max 12)")
			}
			if p.BaseURL == "" {
				p.BaseURL = u.Scheme + "://" + u.Host + "/"
			}
			p.Origins = append(p.Origins, u)
		}
	}
	if p.Name == "" || len(p.Name) > 160 || strings.ContainsRune(p.Name, 0) || p.BaseURL == "" {
		return nil, errors.New("missing // @name or // @origin header")
	}
	return p, nil
}

func (p *Plugin) permits(u *url.URL) bool {
	if u == nil || u.User != nil {
		return false
	}
	for _, origin := range p.Origins {
		if sameOrigin(origin, u) {
			return true
		}
	}
	return false
}

// Check at the transport boundary too, so redirects, preview, reading and
// subsequent translation downloads share the exact same origin restrictions.
type pluginTransport struct {
	plugin *Plugin
	base   http.RoundTripper
}

func (t pluginTransport) RoundTrip(r *http.Request) (*http.Response, error) {
	if !t.plugin.permits(r.URL) {
		return nil, errors.New("undeclared plugin origin")
	}
	return t.base.RoundTrip(r)
}

func (p *Plugin) Client(base *Client) *Client {
	h := *base.httpClient()
	transport := h.Transport
	if transport == nil {
		transport = http.DefaultTransport
	}
	h.Transport = pluginTransport{p, transport}
	return &Client{HTTP: &h}
}

func (p *Plugin) resolve(base, ref string) (string, error) {
	if strings.TrimSpace(ref) == "" {
		return "", errors.New("plugin URL is empty")
	}
	s := resolveRef(base, ref)
	u, err := ValidateHTTPURL(s)
	if err != nil || !p.permits(u) || len(s) > 8192 {
		return "", errors.New("plugin URL outside declared @origin")
	}
	return u.String(), nil
}

// Return only plain data across the WASM boundary, never Go DOM handles.
func selectHTML(ctx context.Context, document, selector string) (string, error) {
	if len(document) > 4<<20 || len(selector) > 256 || len(strings.Fields(selector)) > 2 || strings.ContainsAny(selector, ":~+\\") {
		return "", errors.New("HTML or selector exceeds plugin limits; use simple CSS selectors")
	}
	matcher, err := cascadia.ParseGroup(selector)
	if err != nil {
		return "", err
	}
	root, err := html.Parse(strings.NewReader(document))
	if err != nil {
		return "", err
	}
	type element struct {
		Text string            `json:"text"`
		Attr map[string]string `json:"attr"`
	}
	rows := make([]element, 0)
	total := 0
	for n := range root.Descendants() {
		if ctx.Err() != nil {
			return "", ctx.Err()
		}
		if n.Type != html.ElementNode || !matcher.Match(n) {
			continue
		}
		item := element{Attr: map[string]string{}}
		for _, a := range n.Attr {
			item.Attr[a.Key] = a.Val
			total += len(a.Key) + len(a.Val)
		}
		var text strings.Builder
		for child := range n.Descendants() {
			if child.Type == html.TextNode {
				total += len(child.Data)
				text.WriteString(child.Data)
			}
		}
		if total > 4<<20 || len(rows) >= 5000 {
			return "", errors.New("HTML selection too large")
		}
		item.Text = strings.Join(strings.Fields(text.String()), " ")
		rows = append(rows, item)
	}
	data, err := json.Marshal(rows)
	return string(data), err
}

var pluginSlots = make(chan struct{}, 3)

func (p *Plugin) execute(parent context.Context, client *Client, req PluginRequest) (output string, err error) {
	ctx, cancel := context.WithTimeout(parent, 25*time.Second)
	defer cancel()
	select {
	case pluginSlots <- struct{}{}:
		defer func() { <-pluginSlots }()
	case <-ctx.Done():
		return "", ctx.Err()
	}
	// Wazero terminates the instance on cancellation, including tight JS loops.
	defer func() {
		if recover() != nil {
			err = errors.New("plugin execution interrupted")
		}
		if ctx.Err() != nil {
			err = ctx.Err()
		}
	}()
	dir, err := os.MkdirTemp("", "prism-js-*")
	if err != nil {
		return "", err
	}
	defer os.RemoveAll(dir)
	// Never inherit the daemon's working directory as the WASI filesystem.
	rt, err := qjs.New(qjs.Option{Context: ctx, CWD: filepath.Join(dir, "unmounted"), CloseOnContextDone: true, MemoryLimit: 48 << 20, MaxStackSize: 512 << 10, Stdout: io.Discard, Stderr: io.Discard})
	if err != nil {
		return "", err
	}
	defer rt.Close()
	js := rt.Context()
	calls, requests := 0, 0
	js.SetFunc("__prism", func(this *qjs.This) (*qjs.Value, error) {
		args := this.Args()
		calls++
		if len(args) != 3 || calls > 128 || client == nil || ctx.Err() != nil {
			return nil, errors.New("plugin API unavailable or call limit reached")
		}
		method, a, b := args[0].String(), args[1].String(), args[2].String()
		var result string
		var e error
		switch method {
		case "resolve":
			result, e = p.resolve(a, b)
		case "select":
			result, e = selectHTML(ctx, a, b)
		case "get":
			requests++
			if requests > 8 {
				return nil, errors.New("plugin network budget exceeded")
			}
			target, err := p.resolve(p.BaseURL, a)
			if err != nil {
				return nil, err
			}
			data, _, err := client.doGet(ctx, target, nil, 4<<20)
			if err != nil {
				return nil, errors.New("plugin GET failed: " + err.Error())
			}
			result = string(data)
		default:
			return nil, errors.New("unknown plugin API")
		}
		if e != nil {
			return nil, e
		}
		return js.NewString(result), nil
	})
	base, _ := json.Marshal(p.BaseURL)
	request, _ := json.Marshal(req)
	code := `(async () => {
 const base = ` + string(base) + `;
 const api = Object.freeze({base,
   get: url => __prism('get', String(url), ''),
   json: url => JSON.parse(__prism('get', String(url), '')),
   resolve: (url, from = base) => __prism('resolve', String(from), String(url)),
   select: (html, selector) => JSON.parse(__prism('select', String(html), String(selector)))
 });
 ` + p.Script + `
 if (typeof source !== 'object' || typeof source.home !== 'function' || typeof source.pages !== 'function') throw Error('Define source.home() and source.pages()');
 const input = ` + string(request) + `;
 if (!input.action) return 'ok';
 if(typeof source[input.action] !== 'function') throw Error('Unsupported action: '+input.action);
 return JSON.stringify(await source[input.action](input,api));
})()`
	value, err := js.Eval("source.js", qjs.Code(code))
	if err != nil {
		return "", err
	}
	if value.IsPromise() {
		value, err = value.Await()
		if err != nil {
			return "", err
		}
	}
	if !value.IsString() {
		return "", errors.New("plugin must return a result object")
	}
	output = value.String()
	if len(output) > 4<<20 {
		return "", errors.New("plugin result too large")
	}
	return output, nil
}

func (p *Plugin) Validate(ctx context.Context) error {
	ctx, cancel := context.WithTimeout(ctx, 5*time.Second)
	defer cancel()
	out, e := p.execute(ctx, nil, PluginRequest{})
	if e == nil && out != "ok" {
		return errors.New("invalid plugin")
	}
	return e
}

func (p *Plugin) Browse(ctx context.Context, client *Client, req PluginRequest) (BrowseResult, error) {
	var result BrowseResult
	if len(req.Query) > 4096 || len(req.ID) > 8192 || len(req.Language) > 64 || req.Offset < 0 || req.Offset > 2147483647 {
		return result, errors.New("invalid plugin input")
	}
	switch req.Action {
	case "":
		req.Action = "home"
	case "home", "search", "chapters", "pages":
	default:
		return result, errors.New("invalid source action")
	}
	out, err := p.execute(ctx, p.Client(client), req)
	if err != nil {
		return result, err
	}
	// Deliberately narrow return contract: scripts cannot set request headers,
	// access another saved source, or request local file/command operations.
	var data struct {
		Title            string `json:"title"`
		Next             int    `json:"next_offset"`
		Comics, Chapters []struct{ ID, Title, Description, Language, Cover string }
		Pages            []string `json:"pages"`
		Referer          string   `json:"referer"`
	}
	if err = json.Unmarshal([]byte(out), &data); err != nil {
		return result, fmt.Errorf("plugin result: %w", err)
	}
	result.Title = data.Title
	result.SourceKind = "plugin"
	if data.Next > req.Offset && data.Next <= 2147483647 {
		result.NextOffset = data.Next
	}
	if len(data.Comics)+len(data.Chapters)+len(data.Pages) > 5000 {
		return result, errors.New("paginate the plugin result (max 5000 entries)")
	}
	if req.Action == "pages" {
		if len(data.Pages) == 0 {
			return result, errors.New("plugin returned no pages")
		}
		result.Kind = "pages"
		result.NextOffset = 0
		var headers map[string]string
		if data.Referer != "" {
			ref, e := p.resolve(p.BaseURL, data.Referer)
			if e != nil {
				return result, e
			}
			headers = map[string]string{"Referer": ref}
		}
		for i, ref := range data.Pages {
			u, e := p.resolve(p.BaseURL, ref)
			if e != nil {
				return result, e
			}
			result.Pages = append(result.Pages, PageAsset{Index: i, Filename: filenameFromURL(u, i), URL: u, Headers: headers})
		}
	} else if data.Chapters != nil {
		result.Kind = "chapters"
		for _, ch := range data.Chapters {
			if ch.ID == "" || len(ch.ID) > 8192 || ch.Title == "" || len(ch.Title) > 4096 {
				return result, errors.New("missing chapter id or title")
			}
			result.Chapters = append(result.Chapters, ChapterEntry{ID: ch.ID, Title: ch.Title, SourceKind: "plugin", Language: ch.Language})
		}
	} else {
		if req.Action == "chapters" {
			return result, errors.New("plugin must return chapters")
		}
		if data.Comics == nil {
			return result, errors.New("plugin must return comics or chapters")
		}
		result.Kind = "comics"
		for _, c := range data.Comics {
			if c.ID == "" || len(c.ID) > 8192 || c.Title == "" || len(c.Title) > 4096 {
				return result, errors.New("missing comic id or title")
			}
			var cover string
			if c.Cover != "" {
				cover, err = p.resolve(p.BaseURL, c.Cover)
				if err != nil {
					return result, err
				}
			}
			result.Comics = append(result.Comics, ComicEntry{ID: c.ID, Title: c.Title, Description: c.Description, SourceKind: "plugin", CoverURL: cover})
		}
	}
	return result, nil
}
