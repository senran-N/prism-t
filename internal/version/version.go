package version

// Release metadata variables. Declared as var so -ldflags -X can override values at build time.
var (
	Version          = "0.1.1"
	ProductName      = "Prism-T"
	RepoURL          = "https://github.com/senran-N/prism-t"
	ReleasesURL      = "https://github.com/senran-N/prism-t/releases"
	LatestReleaseAPI = "https://api.github.com/repos/senran-N/prism-t/releases/latest"
)
