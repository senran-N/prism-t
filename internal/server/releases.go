package server

import (
	"context"
	"encoding/json"
	"fmt"
	"io"
	"net/http"
	"strconv"
	"strings"
	"time"

	"prism-t/internal/config"
	"prism-t/internal/version"
)

type UpdateCheckResult struct {
	CurrentVersion string `json:"current_version"`
	LatestVersion  string `json:"latest_version"`
	HasUpdate      bool   `json:"has_update"`
	ReleaseURL     string `json:"release_url"`
	RepoURL        string `json:"repo_url"`
	ReleaseNotes   string `json:"release_notes"`
	PublishedAt    string `json:"published_at,omitempty"`
	Error          string `json:"error,omitempty"`
}

type parsedSemVer struct {
	major int
	minor int
	patch int
	pre   string
}

func parseSemVer(raw string) (parsedSemVer, bool) {
	s := strings.TrimSpace(raw)
	s = strings.TrimPrefix(strings.TrimPrefix(s, "v"), "V")
	if s == "" {
		return parsedSemVer{}, false
	}
	if plus := strings.IndexByte(s, '+'); plus >= 0 {
		s = s[:plus]
	}
	var pre string
	if dash := strings.IndexByte(s, '-'); dash >= 0 {
		pre = s[dash+1:]
		s = s[:dash]
	}
	parts := strings.Split(s, ".")
	if len(parts) == 0 || len(parts) > 3 {
		return parsedSemVer{}, false
	}
	nums := [3]int{}
	for i, p := range parts {
		n, err := strconv.Atoi(p)
		if err != nil || n < 0 {
			return parsedSemVer{}, false
		}
		nums[i] = n
	}
	return parsedSemVer{major: nums[0], minor: nums[1], patch: nums[2], pre: pre}, true
}

// CompareSemVer compares two SemVer strings, returning -1 if a < b, 0 if a == b, +1 if a > b.
func CompareSemVer(a, b string) int {
	va, okA := parseSemVer(a)
	vb, okB := parseSemVer(b)
	if !okA || !okB {
		sa := strings.TrimPrefix(strings.TrimPrefix(strings.TrimSpace(a), "v"), "V")
		sb := strings.TrimPrefix(strings.TrimPrefix(strings.TrimSpace(b), "v"), "V")
		return strings.Compare(sa, sb)
	}
	if va.major != vb.major {
		if va.major < vb.major {
			return -1
		}
		return 1
	}
	if va.minor != vb.minor {
		if va.minor < vb.minor {
			return -1
		}
		return 1
	}
	if va.patch != vb.patch {
		if va.patch < vb.patch {
			return -1
		}
		return 1
	}
	// Release without pre-release tag takes precedence over pre-release (SemVer 2.0.0 §11).
	if va.pre == vb.pre {
		return 0
	}
	if va.pre == "" {
		return 1
	}
	if vb.pre == "" {
		return -1
	}
	ap := strings.Split(va.pre, ".")
	bp := strings.Split(vb.pre, ".")
	for i := 0; i < len(ap) && i < len(bp); i++ {
		if ap[i] == bp[i] {
			continue
		}
		an, errA := strconv.Atoi(ap[i])
		bn, errB := strconv.Atoi(bp[i])
		switch {
		case errA == nil && errB == nil:
			if an < bn {
				return -1
			}
			return 1
		case errA == nil && errB != nil:
			return -1
		case errA != nil && errB == nil:
			return 1
		default:
			return strings.Compare(ap[i], bp[i])
		}
	}
	if len(ap) < len(bp) {
		return -1
	}
	if len(ap) > len(bp) {
		return 1
	}
	return 0
}

// HasNewerVersion returns true strictly when latest is a higher SemVer than current.
func HasNewerVersion(current, latest string) bool {
	if strings.TrimSpace(latest) == "" {
		return false
	}
	return CompareSemVer(latest, current) > 0
}

// CheckLatestRelease queries the GitHub Releases API (with an 8s timeout and optional proxy)
// and never fails catastrophically on offline/404 responses.
func CheckLatestRelease(ctx context.Context, apiURL, currentVersion, proxyURL string) UpdateCheckResult {
	res := UpdateCheckResult{
		CurrentVersion: currentVersion,
		LatestVersion:  currentVersion,
		HasUpdate:      false,
		ReleaseURL:     version.ReleasesURL,
		RepoURL:        version.RepoURL,
	}
	if strings.TrimSpace(apiURL) == "" {
		apiURL = version.LatestReleaseAPI
	}
	checkCtx, cancel := context.WithTimeout(ctx, 8*time.Second)
	defer cancel()

	client := &http.Client{
		Transport: config.NewHTTPTransport(proxyURL),
		Timeout:   8 * time.Second,
	}
	req, err := http.NewRequestWithContext(checkCtx, http.MethodGet, apiURL, nil)
	if err != nil {
		res.Error = fmt.Sprintf("invalid update check URL: %v", err)
		return res
	}
	req.Header.Set("Accept", "application/vnd.github+json")
	req.Header.Set("User-Agent", fmt.Sprintf("%s/%s", version.ProductName, currentVersion))

	resp, err := client.Do(req)
	if err != nil {
		res.Error = fmt.Sprintf("unable to reach release server: %v", err)
		return res
	}
	defer resp.Body.Close()

	if resp.StatusCode == http.StatusNotFound {
		res.Error = "no published GitHub release found yet"
		return res
	}
	if resp.StatusCode != http.StatusOK {
		res.Error = fmt.Sprintf("release server returned HTTP %d", resp.StatusCode)
		return res
	}

	var payload struct {
		TagName     string `json:"tag_name"`
		HTMLURL     string `json:"html_url"`
		Body        string `json:"body"`
		PublishedAt string `json:"published_at"`
	}
	if err := json.NewDecoder(io.LimitReader(resp.Body, 2<<20)).Decode(&payload); err != nil {
		res.Error = fmt.Sprintf("failed to parse release response: %v", err)
		return res
	}

	latest := strings.TrimPrefix(strings.TrimPrefix(strings.TrimSpace(payload.TagName), "v"), "V")
	if latest != "" {
		res.LatestVersion = latest
		res.HasUpdate = HasNewerVersion(currentVersion, latest)
	}
	if u := strings.TrimSpace(payload.HTMLURL); u != "" {
		res.ReleaseURL = u
	}
	res.ReleaseNotes = strings.TrimSpace(payload.Body)
	res.PublishedAt = strings.TrimSpace(payload.PublishedAt)
	return res
}

func (s *Server) handleUpdateCheck(w http.ResponseWriter, r *http.Request) {
	cfg := s.currentConfig()
	s.setup.mu.Lock()
	apiURL := s.setup.updateAPI
	s.setup.mu.Unlock()
	res := CheckLatestRelease(r.Context(), apiURL, version.Version, cfg.ProxyURL)
	writeJSON(w, http.StatusOK, res)
}
