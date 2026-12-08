package source

import (
	"net/http"
	"net/url"
	"strings"
)

// WithOriginHeaders injects library credentials on the transport, after redirects
// have been resolved. Catalog entries and download jobs only need the source ID.
func (c *Client) WithOriginHeaders(baseURL string, headers map[string]string) *Client {
	origin, err := ValidateHTTPURL(baseURL)
	if err != nil || (len(headers) == 0 && origin.User == nil) {
		return c
	}
	bound := make(http.Header, len(headers))
	for k, v := range headers {
		bound.Set(k, v)
	}
	if origin.User != nil && bound.Get("Authorization") == "" {
		password, _ := origin.User.Password()
		auth := http.Request{Header: bound}
		auth.SetBasicAuth(origin.User.Username(), password)
	}
	client := *c.httpClient()
	transport := client.Transport
	if transport == nil {
		transport = http.DefaultTransport
	}
	client.Transport = originHeaders{origin: origin, headers: bound, base: transport}
	return &Client{HTTP: &client, MangaDexBase: c.mdBase()}
}

type originHeaders struct {
	origin  *url.URL
	headers http.Header
	base    http.RoundTripper
}

func effectivePort(u *url.URL) string {
	if port := u.Port(); port != "" {
		return port
	}
	if u.Scheme == "https" {
		return "443"
	}
	return "80"
}

func sameOrigin(a, b *url.URL) bool {
	return a.Scheme == b.Scheme && strings.EqualFold(a.Hostname(), b.Hostname()) && effectivePort(a) == effectivePort(b)
}

func (h originHeaders) RoundTrip(req *http.Request) (*http.Response, error) {
	if sameOrigin(req.URL, h.origin) {
		req = req.Clone(req.Context())
		for key, value := range h.headers {
			req.Header[key] = value
		}
	} else if req.Response != nil && req.Header.Get("Referer") != "" {
		// Redirects may have signed query parameters on the previous library URL.
		req = req.Clone(req.Context())
		if ref, err := url.Parse(req.Header.Get("Referer")); err == nil && ref.Host != "" {
			req.Header.Set("Referer", ref.Scheme+"://"+ref.Host+"/")
		} else {
			req.Header.Del("Referer")
		}
	}
	return h.base.RoundTrip(req)
}
