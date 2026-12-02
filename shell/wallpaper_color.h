// The selector color a wallpaper suggests ("Follow Current Wallpaper"): the most colorful color of the picture that stands
// apart from the rest of it, even when little of the picture has it, held light or dark enough to be read on. The same file
// is SnakeTracker's SnakeWallpaperColor.h: a change here goes there too.
#ifndef SNAKE_WALLPAPER_COLOR_H
#define SNAKE_WALLPAPER_COLOR_H

#include <Bitmap.h>
#include <InterfaceDefs.h>

#include <algorithm>
#include <math.h>
#include <vector>

namespace SnakeWallpaperColor {

struct Lab {
	float l, a, b;
};

struct Sample {		// (outside the function: gcc 2 takes no local type for a vector)
	float r, g, b;
	Lab lab;
};

static inline float
Linear(float c)
{
	c /= 255.0f;
	return c <= 0.04045f ? c / 12.92f : powf((c + 0.055f) / 1.055f, 2.4f);
}

static inline Lab
ToLab(float red, float green, float blue)
{
	const float r = Linear(red), g = Linear(green), b = Linear(blue);
	const float x = (0.4124f * r + 0.3576f * g + 0.1805f * b) / 0.95047f;
	const float y = 0.2126f * r + 0.7152f * g + 0.0722f * b;
	const float z = (0.0193f * r + 0.1192f * g + 0.9505f * b) / 1.08883f;
	const float fx = x > 0.008856f ? cbrtf(x) : 7.787f * x + 16.0f / 116.0f;
	const float fy = y > 0.008856f ? cbrtf(y) : 7.787f * y + 16.0f / 116.0f;
	const float fz = z > 0.008856f ? cbrtf(z) : 7.787f * z + 16.0f / 116.0f;
	Lab lab = { 116.0f * fy - 16.0f, 500.0f * (fx - fy), 200.0f * (fy - fz) };
	return lab;
}

static inline float
Distance(const Lab& one, const Lab& two)
{
	const float l = one.l - two.l, a = one.a - two.a, b = one.b - two.b;
	return sqrtf(l * l + a * a + b * b);
}

static inline float
Channel(float p, float q, float t)
{
	if (t < 0)
		t += 1;
	if (t > 1)
		t -= 1;
	if (t < 1.0f / 6)
		return p + (q - p) * 6 * t;
	if (t < 0.5f)
		return q;
	if (t < 2.0f / 3)
		return p + (q - p) * (2.0f / 3 - t) * 6;
	return p;
}

// The color with its hue kept, its lightness and saturation in a range that makes a selector.
static inline rgb_color
Readable(float red, float green, float blue)
{
	const float r = red / 255, g = green / 255, b = blue / 255;
	const float high = std::max(r, std::max(g, b)), low = std::min(r, std::min(g, b));
	float lightness = (high + low) / 2, saturation = 0, hue = 0;
	if (high > low) {
		const float span = high - low;
		saturation = lightness > 0.5f ? span / (2 - high - low) : span / (high + low);
		if (high == r)
			hue = (g - b) / span + (g < b ? 6 : 0);
		else if (high == g)
			hue = (b - r) / span + 2;
		else
			hue = (r - g) / span + 4;
		hue /= 6;
	}
	lightness = std::min(0.66f, std::max(0.42f, lightness));
	if (saturation > 0.08f)
		saturation = std::max(0.55f, saturation);
	const float q = lightness < 0.5f ? lightness * (1 + saturation) : lightness + saturation - lightness * saturation;
	const float p = 2 * lightness - q;
	rgb_color color;
	color.red = (uint8)(Channel(p, q, hue + 1.0f / 3) * 255 + 0.5f);
	color.green = (uint8)(Channel(p, q, hue) * 255 + 0.5f);
	color.blue = (uint8)(Channel(p, q, hue - 1.0f / 3) * 255 + 0.5f);
	color.alpha = 255;
	return color;
}

// The color a B_RGB32 / B_RGBA32 picture suggests. False when it has none worth taking (it is nearly without color): the
// color chosen by the user stays then.
static inline bool
Suggest(const BBitmap* picture, rgb_color* color)
{
	if (picture == NULL || picture->InitCheck() != B_OK
		|| (picture->ColorSpace() != B_RGB32 && picture->ColorSpace() != B_RGBA32))
		return false;
	const int width = picture->Bounds().IntegerWidth() + 1, height = picture->Bounds().IntegerHeight() + 1;
	if (width < 4 || height < 4)
		return false;

	// a grid of samples, each the mean of a few pixels
	const int columns = std::min(width, 160), rows = std::min(height, 90);
	std::vector<Sample> samples;
	samples.reserve((size_t)columns * rows);
	const uint8* bits = (const uint8*)picture->Bits();
	const int32 stride = picture->BytesPerRow();
	for (int row = 0; row < rows; row++) {
		for (int column = 0; column < columns; column++) {
			const int left = column * width / columns, right = std::max(left + 1, (column + 1) * width / columns);
			const int top = row * height / rows, bottom = std::max(top + 1, (row + 1) * height / rows);
			const int stepX = std::max(1, (right - left) / 4), stepY = std::max(1, (bottom - top) / 4);
			float r = 0, g = 0, b = 0;
			int count = 0;
			for (int y = top; y < bottom; y += stepY) {
				for (int x = left; x < right; x += stepX) {
					const uint8* pixel = bits + y * stride + x * 4;
					b += pixel[0];
					g += pixel[1];
					r += pixel[2];
					count++;
				}
			}
			Sample sample = { r / count, g / count, b / count, { 0, 0, 0 } };
			sample.lab = ToLab(sample.r, sample.g, sample.b);
			samples.push_back(sample);
		}
	}

	// eight groups of alike colors, started far apart
	const int kGroups = 8;
	Lab centers[kGroups];
	centers[0] = samples[0].lab;
	for (int k = 1; k < kGroups; k++) {
		float farthest = -1;
		for (size_t i = 0; i < samples.size(); i += 7) {
			float nearest = 1e9f;
			for (int j = 0; j < k; j++)
				nearest = std::min(nearest, Distance(samples[i].lab, centers[j]));
			if (nearest > farthest) {
				farthest = nearest;
				centers[k] = samples[i].lab;
			}
		}
	}
	std::vector<int> group(samples.size(), 0);
	int counts[kGroups];
	float sums[kGroups][6];
	for (int turn = 0; turn < 12; turn++) {
		for (int k = 0; k < kGroups; k++) {
			counts[k] = 0;
			for (int c = 0; c < 6; c++)
				sums[k][c] = 0;
		}
		for (size_t i = 0; i < samples.size(); i++) {
			int best = 0;
			float nearest = 1e9f;
			for (int k = 0; k < kGroups; k++) {
				const float distance = Distance(samples[i].lab, centers[k]);
				if (distance < nearest) {
					nearest = distance;
					best = k;
				}
			}
			counts[best]++;
			const Sample& s = samples[i];
			const float values[6] = { s.lab.l, s.lab.a, s.lab.b, s.r, s.g, s.b };
			for (int c = 0; c < 6; c++)
				sums[best][c] += values[c];
		}
		for (int k = 0; k < kGroups; k++) {
			if (counts[k] == 0)
				continue;
			centers[k].l = sums[k][0] / counts[k];
			centers[k].a = sums[k][1] / counts[k];
			centers[k].b = sums[k][2] / counts[k];
		}
	}

	Lab mean = { 0, 0, 0 };
	for (int k = 0; k < kGroups; k++) {
		mean.l += sums[k][0] / samples.size();
		mean.a += sums[k][1] / samples.size();
		mean.b += sums[k][2] / samples.size();
	}
	int chosen = -1;
	float most = 0;
	for (int k = 0; k < kGroups; k++) {
		const float share = (float)counts[k] / samples.size();
		if (counts[k] == 0 || share < 0.004f)
			continue;
		const float chroma = hypotf(centers[k].a, centers[k].b);
		const float score = (Distance(centers[k], mean) + 10) * powf(chroma + 4, 1.6f) * powf(share, 0.25f);
		if (score > most) {
			most = score;
			chosen = k;
		}
	}
	if (chosen < 0 || hypotf(centers[chosen].a, centers[chosen].b) < 12.0f) {
		// A muted picture: no color stands out, so the tint it has most of is taken (made as strong as the others by
		// Readable()). A picture in black and white, whose faint casts stay under the limits, has none.
		chosen = -1;
		most = 0;
		for (int k = 0; k < kGroups; k++) {
			const float share = (float)counts[k] / samples.size();
			const float chroma = hypotf(centers[k].a, centers[k].b);
			if (share < 0.03f || chroma < 5.0f)
				continue;
			if (share * chroma > most) {
				most = share * chroma;
				chosen = k;
			}
		}
		if (chosen < 0)
			return false;
	}
	*color = Readable(sums[chosen][3] / counts[chosen], sums[chosen][4] / counts[chosen], sums[chosen][5] / counts[chosen]);
	return true;
}

}	// namespace SnakeWallpaperColor

#endif	// SNAKE_WALLPAPER_COLOR_H
