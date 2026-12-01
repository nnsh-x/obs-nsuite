// Preview of Redact Blur on an image without OBS (CPU reference, blur-core).
//
// Writes <out>/compare.png: zoomed crops around the rectangle, stacked:
//   original | blur radius 0 (fill only) | 24 | 60 (default)
// and <out>/redact.png: the full image at the default settings.
//
// Without --input a synthetic scene with diagonal lines through the rectangle
// is used. Run via tools\run-blur-preview.bat, which puts Qt on PATH.
//
// Usage: blur-preview --out DIR [--input IMAGE] [--rect X Y W H] [--zoom N] [--radii LIST]
//   --radii: comma-separated blur radii, one row each (default: 0,10,<default>,40)

#include "filters/blur/blur-core.hpp"

#include <QColor>
#include <QDir>
#include <QFont>
#include <QGuiApplication>
#include <QImage>
#include <QPainter>
#include <QStringList>

#include <algorithm>
#include <cmath>
#include <cstdio>
#include <vector>

using namespace nsuite::blur;

namespace {

Image from_qimage(const QImage &source)
{
	const QImage q = source.convertToFormat(QImage::Format_RGBA8888);
	Image img{q.width(), q.height(), std::vector<uint8_t>(static_cast<size_t>(q.width()) * q.height() * 4)};
	for (int y = 0; y < q.height(); ++y)
		std::copy_n(q.constScanLine(y), q.width() * 4, &img.rgba[static_cast<size_t>(y) * q.width() * 4]);
	return img;
}

QImage to_qimage(const Image &img)
{
	QImage q(img.width, img.height, QImage::Format_RGBA8888);
	for (int y = 0; y < img.height; ++y)
		std::copy_n(&img.rgba[static_cast<size_t>(y) * img.width * 4], img.width * 4, q.scanLine(y));
	return q;
}

// Synthetic scene: gradient, diagonal lines at several angles crossing a
// UID-like rectangle near the bottom right, and white "text" blocks inside it.
Image synthetic_scene(int w, int h, const Rect &r)
{
	Image img{w, h, std::vector<uint8_t>(static_cast<size_t>(w) * h * 4)};
	struct Line {
		double px, py, angle_deg, half_width;
		uint8_t rgb[3];
	};
	const double cx = (r.x0 + r.x1) / 2.0, cy = (r.y0 + r.y1) / 2.0;
	const Line lines[] = {
		{cx - 70, cy, 30, 2.0, {230, 80, 60}},    {cx, cy, 60, 1.5, {250, 210, 70}},
		{cx + 60, cy, 135, 2.5, {70, 200, 120}},  {cx - 20, cy, 160, 4.0, {40, 40, 60}},
		{cx + 110, cy, 75, 1.0, {240, 240, 240}},
	};
	for (int y = 0; y < h; ++y)
		for (int x = 0; x < w; ++x) {
			double c[3] = {40.0 + 120.0 * x / w, 70.0 + 90.0 * y / h, 150.0 - 60.0 * x / w};
			// Soft checker for texture.
			if (((x / 24) + (y / 24)) % 2 == 0)
				for (double &v : c)
					v *= 0.92;
			for (const Line &l : lines) {
				const double a = l.angle_deg * 3.14159265358979 / 180.0;
				const double dist =
					std::abs(-(x + 0.5 - l.px) * std::sin(a) + (y + 0.5 - l.py) * std::cos(a));
				const double cover = std::clamp(l.half_width + 0.5 - dist, 0.0, 1.0);
				for (int k = 0; k < 3; ++k)
					c[k] = c[k] * (1 - cover) + l.rgb[k] * cover;
			}
			uint8_t *p = img.px(x, y);
			for (int k = 0; k < 3; ++k)
				p[k] = static_cast<uint8_t>(std::clamp(c[k], 0.0, 255.0));
			p[3] = 255;
		}
	// "Text" inside the rectangle, to show it disappears.
	const int gh = std::max(4, r.height() * 6 / 10);
	const int gy = r.y0 + (r.height() - gh) / 2;
	for (int gx = r.x0 + gh / 2; gx + gh / 2 < r.x1 - gh / 2; gx += gh * 3 / 4)
		for (int y = gy; y < gy + gh; ++y)
			for (int x = gx; x < gx + gh / 2; ++x) {
				uint8_t *p = img.px(x, y);
				p[0] = p[1] = p[2] = 255;
			}
	return img;
}

Image redact(const Image &source, const Rect &rect, int blur_radius)
{
	Image img = source;
	Params p;
	p.blur_radius = blur_radius;
	apply(img, rect, p);
	return img;
}
struct Row {
	QString label;
	Image image;
	bool mark_rect;
};

} // namespace

int main(int argc, char **argv)
{
	QGuiApplication app(argc, argv);
	const QStringList args = app.arguments();

	QString out_dir, input;
	Rect rect{650, 488, 910, 518};
	bool rect_given = false;
	int zoom = 0;
	std::vector<int> radii = {0, 10, Params{}.blur_radius, 40};
	for (int i = 1; i < args.size(); ++i) {
		const QString &a = args[i];
		if (a == "--out" && i + 1 < args.size()) {
			out_dir = args[++i];
		} else if (a == "--input" && i + 1 < args.size()) {
			input = args[++i];
		} else if (a == "--rect" && i + 4 < args.size()) {
			const int x = args[++i].toInt(), y = args[++i].toInt();
			const int w = args[++i].toInt(), h = args[++i].toInt();
			rect = Rect{x, y, x + w, y + h};
			rect_given = true;
		} else if (a == "--radii" && i + 1 < args.size()) {
			radii.clear();
			for (const QString &v : args[++i].split(',', Qt::SkipEmptyParts))
				radii.push_back(v.trimmed().toInt());
		} else if (a == "--zoom" && i + 1 < args.size()) {
			zoom = args[++i].toInt();
		} else {
			std::printf(
				"usage: blur-preview --out DIR [--input IMAGE] [--rect X Y W H] [--zoom N] [--radii LIST]\n");
			return 1;
		}
	}
	if (out_dir.isEmpty()) {
		std::printf("--out is required\n");
		return 1;
	}

	Image source;
	if (input.isEmpty()) {
		source = synthetic_scene(960, 540, rect);
	} else {
		QImage q(input);
		if (q.isNull()) {
			std::printf("could not read %s\n", qPrintable(input));
			return 1;
		}
		source = from_qimage(q);
		if (!rect_given) {
			std::printf("--rect is required with --input\n");
			return 1;
		}
	}
	if (!clip_rect(rect, source.width, source.height)) {
		std::printf("rectangle is outside the image\n");
		return 1;
	}

	QDir().mkpath(out_dir);
	std::vector<Row> rows;
	rows.push_back({QString::fromUtf8("원본"), source, true});
	for (int blur_radius : radii) {
		const Image img = redact(source, rect, blur_radius);
		QString label = blur_radius == 0 ? QString::fromUtf8("블러 0 (채우기만)")
						 : QString::fromUtf8("블러 %1").arg(blur_radius);
		if (blur_radius == Params{}.blur_radius) {
			label += QString::fromUtf8(" (기본)");
			to_qimage(img).save(QDir(out_dir).filePath("redact.png"));
		}
		rows.push_back({label, img, false});
	}
	const int nrows = static_cast<int>(rows.size());
	// Crop: the rectangle plus a margin, zoomed with nearest neighbour.
	const int margin = std::max(24, rect.height());
	Rect crop{rect.x0 - margin, rect.y0 - margin, rect.x1 + margin, rect.y1 + margin};
	clip_rect(crop, source.width, source.height);
	if (zoom <= 0)
		zoom = std::clamp(1200 / std::max(1, crop.width()), 1, 8);
	const int cell_w = crop.width() * zoom, cell_h = crop.height() * zoom;

	const int label_w = 170, gap = 8;
	QImage sheet(label_w + cell_w + gap, nrows * (cell_h + gap), QImage::Format_RGB32);
	sheet.fill(QColor(28, 28, 30));
	QPainter painter(&sheet);
	painter.setPen(QColor(235, 235, 235));
	painter.setFont(QFont("Malgun Gothic", 11));

	for (int ri = 0; ri < nrows; ++ri) {
		const int top = ri * (cell_h + gap);
		painter.drawText(QRect(8, top, label_w - 16, cell_h),
				 Qt::AlignVCenter | Qt::AlignLeft | Qt::TextWordWrap, rows[ri].label);
		const Image &img = rows[ri].image;
		const QImage cell = to_qimage(img)
					    .copy(crop.x0, crop.y0, crop.width(), crop.height())
					    .scaled(cell_w, cell_h, Qt::IgnoreAspectRatio, Qt::FastTransformation);
		painter.drawImage(label_w, top, cell);
		if (rows[ri].mark_rect) {
			// Mark the rectangle on the original only.
			painter.save();
			painter.setPen(QPen(QColor(255, 60, 60), 1, Qt::DashLine));
			painter.drawRect(label_w + (rect.x0 - crop.x0) * zoom, top + (rect.y0 - crop.y0) * zoom,
					 rect.width() * zoom - 1, rect.height() * zoom - 1);
			painter.restore();
		}
	}
	painter.end();

	const QString path = QDir(out_dir).filePath("compare.png");
	if (!sheet.save(path)) {
		std::printf("could not write %s\n", qPrintable(path));
		return 1;
	}
	std::printf("wrote %s (zoom %dx, rect %d,%d %dx%d)\n", qPrintable(QDir::toNativeSeparators(path)), zoom,
		    rect.x0, rect.y0, rect.width(), rect.height());
	return 0;
}
