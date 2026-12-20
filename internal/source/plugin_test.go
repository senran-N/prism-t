package source

import (
	"context"
	"fmt"
	"net/http"
	"net/http/httptest"
	"testing"
	"time"
)

func TestPluginRuntime(t *testing.T) {
	srv := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) { fmt.Fprint(w, `<a href="/p/1.png">One</a>`) }))
	defer srv.Close()
	script := "// @name Shelf\n// @origin " + srv.URL + `
const source={home(){return {chapters:[{id:"a",title:"A"}]}},async pages({id},api){const rows=api.select(await api.get('/chapter/'+id),'a');return {pages:rows.map(row=>row.attr.href)}}};`
	p, err := ParsePlugin(script)
	if err != nil {
		t.Fatal(err)
	}
	if err = p.Validate(t.Context()); err != nil {
		t.Fatal(err)
	}
	cl := &Client{HTTP: srv.Client()}
	res, err := p.Browse(t.Context(), cl, PluginRequest{Action: "pages", ID: "a"})
	if err != nil || len(res.Pages) != 1 || res.Pages[0].URL != srv.URL+"/p/1.png" {
		t.Fatal(res, err)
	}
	p.Script = `const source={home(){},pages(){return {pages:['https://elsewhere.invalid/a.png']}}}`
	if _, err = p.Browse(t.Context(), cl, PluginRequest{Action: "pages"}); err == nil {
		t.Fatal("accepted foreign URL")
	}
	p.Script = `const source={home(){while(true){}},pages(){}}`
	ctx, cancel := context.WithTimeout(t.Context(), 200*time.Millisecond)
	defer cancel()
	if _, err = p.Browse(ctx, cl, PluginRequest{}); err == nil {
		t.Fatal("loop was not interrupted")
	}
}

func TestUserSourceSearchAndPageResolution(t *testing.T) {
	srv := httptest.NewTLSServer(http.HandlerFunc(func(w http.ResponseWriter, r *http.Request) {
		switch r.URL.Path {
		case "/catalog":
			fmt.Fprint(w, `<a href="/entry">A Title</a><a href="/other">Other</a>`)
		case "/entry":
			fmt.Fprint(w, `{"page":"/example.png"}`)
		default:
			http.NotFound(w, r)
		}
	}))
	defer srv.Close()
	p, err := ParsePlugin("// @name Test\n// @origin " + srv.URL + `
const source = {
  async home({query}, api) {
    const rows=api.select(await api.get('/catalog'), 'a[href]');
    return {chapters:rows.filter(a=>a.text===query).map(a=>({id:a.attr.href,title:a.text}))};
  },
  search(input, api) {return this.home(input, api)},
  pages({id}, api) {return {pages:[api.json(id).page]}}
};`)
	if err != nil {
		t.Fatal(err)
	}
	cl := &Client{HTTP: srv.Client()}
	r, err := p.Browse(t.Context(), cl, PluginRequest{Action: "search", Query: "A Title"})
	if err != nil || len(r.Chapters) != 1 || r.Chapters[0].ID != "/entry" {
		t.Fatal(r, err)
	}
	r, err = p.Browse(t.Context(), cl, PluginRequest{Action: "pages", ID: r.Chapters[0].ID})
	if err != nil || len(r.Pages) != 1 || r.Pages[0].URL != srv.URL+"/example.png" {
		t.Fatal(r, err)
	}
}
