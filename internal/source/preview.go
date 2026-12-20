package source

import (
	"bytes"
	"context"
	"image"
	"image/png"
	"strings"

	"golang.org/x/image/draw"
	"prism-t/internal/apperr"
)

// PreviewPage returns a sidebar-sized PNG. The import still uses the original asset.
func (c *Client) PreviewPage(ctx context.Context, page PageAsset) ([]byte, error) {
	return c.readerImage(ctx, page, 512)
}

func (c *Client) ReadPage(ctx context.Context, page PageAsset) ([]byte, error) {
	return c.readerImage(ctx, page, 0)
}

func (c *Client) readerImage(ctx context.Context, page PageAsset, edge int) ([]byte, error) {
	if _, err := ValidateHTTPURL(page.URL); err != nil {
		return nil, apperr.New(400, "invalid_request", "invalid preview page URL")
	}
	var headers map[string]string
	for name, value := range page.Headers {
		if strings.EqualFold(name, "Referer") {
			if _, err := ValidateHTTPURL(value); err != nil {
				return nil, apperr.New(400, "invalid_request", "invalid reader URL")
			}
			headers = map[string]string{"Referer": value}
		}
	}
	b, _, err := c.doGet(ctx, page.URL, headers, maxImageBytes)
	if err != nil {
		return nil, err
	}
	return ReaderPNG(b, edge)
}

func (c *Client) ReadArchive(ctx context.Context, address string) ([]byte, error) {
	raw, _, e := c.doGet(ctx, address, nil, maxDownloadBytes)
	return raw, e
}

func ReaderPNG(b []byte, edge int) ([]byte, error) {
	cfg, format, err := image.DecodeConfig(bytes.NewReader(b))
	if err != nil {
		return nil, apperr.New(422, "unreadable_page", "图源返回的内容无法解码为漫画图片")
	}
	const maxPixels = 64 << 20
	if cfg.Width <= 0 || cfg.Height <= 0 || cfg.Width > maxPixels/cfg.Height {
		return nil, apperr.New(413, "preview_too_large", "图片超出缩略图解码上限")
	}
	if edge == 0 && format == "png" {
		return b, nil
	}
	src, _, err := image.Decode(bytes.NewReader(b))
	if err != nil {
		return nil, apperr.New(422, "unreadable_page", "漫画图片不完整，无法预览")
	}
	if edge == 0 {
		var output bytes.Buffer
		enc := png.Encoder{CompressionLevel: png.BestSpeed}
		err = enc.Encode(&output, src)
		return output.Bytes(), err
	}
	w, h := cfg.Width, cfg.Height
	if longest := max(w, h); longest > edge {
		w, h = max(1, int(int64(w)*int64(edge)/int64(longest))), max(1, int(int64(h)*int64(edge)/int64(longest)))
	}
	dst := image.NewNRGBA(image.Rect(0, 0, w, h))
	draw.ApproxBiLinear.Scale(dst, dst.Bounds(), src, src.Bounds(), draw.Src, nil)
	var output bytes.Buffer
	err = png.Encode(&output, dst)
	return output.Bytes(), err
}
