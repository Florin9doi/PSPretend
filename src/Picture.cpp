// SPDX-License-Identifier: GPL-2.0-or-later
#include "Picture.h"

#include <algorithm>
#include <csetjmp>
#include <cstdio>
#include <cstdlib>

#include <jpeglib.h>

#include "Accessory.h"

struct Image {
	int width = 0;
	int height = 0;
	std::vector<uint8_t> rgb;
};

struct ErrorHandler {
	jpeg_error_mgr base;
	jmp_buf jump;
};

static void OnJpegError(j_common_ptr info) {
	char message[JMSG_LENGTH_MAX];
	info->err->format_message(info, message);
	fprintf(stderr, "JPEG: %s\n", message);
	longjmp(((ErrorHandler *)info->err)->jump, 1);
}

static bool Decode(FILE *file, Image *image) {
	jpeg_decompress_struct info;
	ErrorHandler error;
	info.err = jpeg_std_error(&error.base);
	error.base.error_exit = &OnJpegError;
	if (setjmp(error.jump)) {
		jpeg_destroy_decompress(&info);
		return false;
	}
	jpeg_create_decompress(&info);
	jpeg_stdio_src(&info, file);
	jpeg_read_header(&info, TRUE);
	info.out_color_space = JCS_RGB;
	jpeg_start_decompress(&info);
	image->width = (int)info.output_width;
	image->height = (int)info.output_height;
	image->rgb.resize((size_t)image->width * image->height * 3);
	while (info.output_scanline < info.output_height) {
		JSAMPROW row = &image->rgb[(size_t)info.output_scanline * image->width * 3];
		jpeg_read_scanlines(&info, &row, 1);
	}
	jpeg_finish_decompress(&info);
	jpeg_destroy_decompress(&info);
	return true;
}

// The file, once it has been read. Null if there's none.
static const Image *LoadPicture() {
	static bool loaded = false;
	static Image image;
	if (!loaded && !g_picture.empty()) {
		FILE *file = fopen(g_picture.c_str(), "rb");
		if (!file || !Decode(file, &image)) {
			fprintf(stderr, "Can't read %s, using the test pattern\n", g_picture.c_str());
			image = Image();
		}
		if (file) {
			fclose(file);
		}
	}
	loaded = true;
	return image.rgb.empty() ? nullptr : &image;
}

static void DrawFile(const Image &image, int width, int height, double zoom, uint8_t *rgb) {
	// Fills the picture, cutting off what sticks out.
	const double scale = std::min((double)image.width / width, (double)image.height / height) / zoom;
	const double left = (image.width - width * scale) / 2;
	const double top = (image.height - height * scale) / 2;
	for (int y = 0; y < height; y++) {
		const int sy = std::min((int)(top + y * scale), image.height - 1);
		for (int x = 0; x < width; x++) {
			const int sx = std::min((int)(left + x * scale), image.width - 1);
			const uint8_t *from = &image.rgb[((size_t)sy * image.width + sx) * 3];
			*rgb++ = from[0];
			*rgb++ = from[1];
			*rgb++ = from[2];
		}
	}
}

static void DrawPattern(int width, int height, uint32_t frame, double zoom, uint8_t *rgb) {
	const int size = height / 5;
	const int travelX = width - size;
	const int travelY = height - size;
	const int step = std::max(1, width / 80);
	// Bounces between the sides.
	auto bounce = [](int position, int travel) {
		const int p = position % (2 * travel);
		return p < travel ? p : 2 * travel - p;
	};
	const int left = bounce((int)(frame % 100000) * step, travelX);
	const int top = bounce((int)(frame % 100000) * step / 2, travelY);
	for (int row = 0; row < height; row++) {
		const int y = (int)(height / 2.0 + (row - height / 2.0) / zoom);
		for (int column = 0; column < width; column++) {
			const int x = (int)(width / 2.0 + (column - width / 2.0) / zoom);
			const bool square = x >= left && x < left + size && y >= top && y < top + size;
			if (square) {
				rgb[0] = rgb[1] = rgb[2] = 0x20;
			} else if (y < height * 3 / 4) {
				// White, yellow, cyan, green, magenta, red and blue bars.
				const int bar = 7 - x * 7 / width;
				rgb[0] = bar & 2 ? 0xC0 : 0;
				rgb[1] = bar & 4 ? 0xC0 : 0;
				rgb[2] = bar & 1 ? 0xC0 : 0;
			} else {
				rgb[0] = rgb[1] = rgb[2] = (uint8_t)(x * 255 / width);
			}
			rgb += 3;
		}
	}
}

static std::vector<uint8_t> Encode(const std::vector<uint8_t> &rgb, int width, int height, int quality) {
	jpeg_compress_struct info;
	jpeg_error_mgr error;
	info.err = jpeg_std_error(&error);
	jpeg_create_compress(&info);
	unsigned char *buffer = nullptr;
	unsigned long size = 0;
	jpeg_mem_dest(&info, &buffer, &size);
	info.image_width = width;
	info.image_height = height;
	info.input_components = 3;
	info.in_color_space = JCS_RGB;
	// Baseline 4:2:0 with the standard Huffman tables.
	jpeg_set_defaults(&info);
	jpeg_set_quality(&info, quality, TRUE);
	jpeg_start_compress(&info, TRUE);
	while (info.next_scanline < info.image_height) {
		JSAMPROW row = (JSAMPROW)&rgb[(size_t)info.next_scanline * width * 3];
		jpeg_write_scanlines(&info, &row, 1);
	}
	jpeg_finish_compress(&info);
	jpeg_destroy_compress(&info);
	std::vector<uint8_t> result(buffer, buffer + size);
	free(buffer);
	return result;
}

std::vector<uint8_t> EncodePicture(int width, int height, uint32_t frame, double zoom, size_t maxSize) {
	std::vector<uint8_t> rgb((size_t)width * height * 3);
	if (const Image *image = LoadPicture()) {
		DrawFile(*image, width, height, zoom, rgb.data());
	} else {
		DrawPattern(width, height, frame, zoom, rgb.data());
	}
	for (int quality = 80; quality >= 10; quality -= 10) {
		std::vector<uint8_t> jpeg = Encode(rgb, width, height, quality);
		if (jpeg.size() <= maxSize) {
			return jpeg;
		}
	}
	return {};
}
