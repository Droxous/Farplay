// SPDX-License-Identifier: LicenseRef-AGPL-3.0-only-OpenSSL
#include "enhance.h"
#include "log.h"

#include <algorithm>
#include <cmath>
#include <cstring>

#ifdef _WIN32
#include <d3d11.h>
#include <d3dcompiler.h>
#endif

namespace fp {

#ifdef _WIN32

namespace {

const char kShaders[] = R"(
cbuffer Settings : register(b0)
{
	float4 source;  // the part of the picture to show, in its pixels: x, y, width, height
	float2 target;  // the size of the result
	float gain;
	float limit;
};
Texture2D<float4> picture : register(t0);

float4 whole(uint id : SV_VertexID) : SV_Position
{
	// One triangle that covers everything
	float2 p = float2(id == 1 ? 2.0 : 0.0, id == 2 ? 2.0 : 0.0);
	return float4(p.x * 2.0 - 1.0, 1.0 - p.y * 2.0, 0.0, 1.0);
}

float brightness(float3 c)
{
	return dot(c, float3(0.2126, 0.7152, 0.0722));
}

// Every pixel is pushed away from the average brightness of its four neighbours. How far
// is limited, so that hard edges don't grow bright halos.
float3 at(int2 p)
{
	return picture.Load(int3(clamp(p, int2(0, 0), int2(target) - 1), 0)).rgb;
}

float4 sharpen(float4 position : SV_Position) : SV_Target
{
	int2 p = int2(position.xy);
	float3 c = at(p);
	float around = brightness(at(p + int2(-1, 0))) + brightness(at(p + int2(1, 0)))
		+ brightness(at(p + int2(0, -1))) + brightness(at(p + int2(0, 1)));
	float detail = brightness(c) - around * 0.25;
	return float4(saturate(c + clamp(detail * gain, -limit, limit)), 1.0);
}

// Catmull-Rom: sharp across an edge
float4 across(float4 x)
{
	x = abs(x);
	float4 near_part = (1.5 * x - 2.5) * x * x + 1.0;
	float4 far_part = ((-0.5 * x + 2.5) * x - 4.0) * x + 2.0;
	return x < 1.0 ? near_part : (x < 2.0 ? far_part : float4(0.0, 0.0, 0.0, 0.0));
}

// A soft hill: smooth along an edge, so that slanted lines don't show steps
float4 along(float4 x)
{
	float4 h = saturate(1.0 - x * x * 0.25);
	return h * h;
}

// Enlarges from the 4 x 4 pixels around a point. Where there is an edge, it is found out
// which way it runs, and the pixels are weighed along and across it.
float4 upscale(float4 position : SV_Position) : SV_Target
{
	float2 where = position.xy / target * source.zw + source.xy - 0.5;
	int2 base = int2(floor(where));
	float2 f = where - floor(where);
	int2 low = int2(floor(source.xy));
	int2 high = int2(ceil(source.xy + source.zw)) - 1;

	float3 c[16];
	float b[16];
	[unroll] for(int i = 0; i < 16; i++)
	{
		int2 offset = int2(i % 4, i / 4) - 1;
		c[i] = picture.Load(int3(clamp(base + offset, low, high), 0)).rgb;
		b[i] = brightness(c[i]);
	}

	// How the brightness changes around the point, from the four pixels next to it
	float4 weight = float4((1.0 - f.x) * (1.0 - f.y), f.x * (1.0 - f.y), (1.0 - f.x) * f.y, f.x * f.y);
	float4 gx = float4(b[6] - b[4], b[7] - b[5], b[10] - b[8], b[11] - b[9]);
	float4 gy = float4(b[9] - b[1], b[10] - b[2], b[13] - b[5], b[14] - b[6]);
	float xx = dot(weight, gx * gx);
	float xy = dot(weight, gx * gy);
	float yy = dot(weight, gy * gy);
	float2 twice = float2(xx - yy, 2.0 * xy); // the direction, with its angle doubled
	float size = length(twice);
	float edge = saturate(size / (xx + yy + 0.00001) * 1.5 - 0.5) * saturate((xx + yy) * 60.0);
	float cos2 = size > 0.000001 ? twice.x / size : 1.0;
	float2 normal = float2(sqrt(saturate(0.5 + 0.5 * cos2)), sqrt(saturate(0.5 - 0.5 * cos2)));
	if(xy < 0.0)
		normal.y = -normal.y;

	float4 wx = across(float4(-1.0, 0.0, 1.0, 2.0) - f.x);
	float4 wy = across(float4(-1.0, 0.0, 1.0, 2.0) - f.y);
	float3 plain = float3(0.0, 0.0, 0.0);
	float3 guided = float3(0.0, 0.0, 0.0);
	float total = 0.0;
	[unroll] for(int row = 0; row < 4; row++)
	{
		float4 dx = float4(-1.0, 0.0, 1.0, 2.0) - f.x;
		float dy = float(row) - 1.0 - f.y;
		float4 w = across(dx * normal.x + dy * normal.y) * along(dy * normal.x - dx * normal.y);
		float3 c0 = c[row * 4], c1 = c[row * 4 + 1], c2 = c[row * 4 + 2], c3 = c[row * 4 + 3];
		plain += (c0 * wx.x + c1 * wx.y + c2 * wx.z + c3 * wx.w) * wy[row];
		guided += c0 * w.x + c1 * w.y + c2 * w.z + c3 * w.w;
		total += w.x + w.y + w.z + w.w;
	}
	guided = total > 0.1 ? guided / total : plain;
	float3 result = lerp(plain, guided, edge);
	// Nothing brighter or darker than what is next to it: no ghosts beside edges
	float3 least = min(min(c[5], c[6]), min(c[9], c[10]));
	float3 most = max(max(c[5], c[6]), max(c[9], c[10]));
	return float4(clamp(result, least, most), 1.0);
}
)";

struct ShaderSettings
{
	float source[4];
	float target[2];
	float gain;
	float limit;
};

template<typename T>
void drop(T *&object)
{
	if(object)
		object->Release();
	object = nullptr;
}

ID3D11Device *device_of(SDL_Renderer *renderer)
{
	return (ID3D11Device *)SDL_GetPointerProperty(SDL_GetRendererProperties(renderer), SDL_PROP_RENDERER_D3D11_DEVICE_POINTER, nullptr);
}

// A texture that is drawn into and read from, by SDL as well as here
struct Layer
{
	SDL_Texture *texture = nullptr;
	ID3D11RenderTargetView *target = nullptr;
	ID3D11ShaderResourceView *view = nullptr;
	int width = 0, height = 0;

	void clear()
	{
		drop(target);
		drop(view);
		if(texture)
			SDL_DestroyTexture(texture);
		texture = nullptr;
		width = height = 0;
	}

	bool ensure(SDL_Renderer *renderer, ID3D11Device *device, int w, int h)
	{
		if(texture && width == w && height == h)
			return true;
		clear();
		texture = SDL_CreateTexture(renderer, SDL_PIXELFORMAT_ARGB8888, SDL_TEXTUREACCESS_TARGET, w, h);
		if(!texture)
			return false;
		SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_NONE);
		SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_LINEAR);
		ID3D11Texture2D *raw = (ID3D11Texture2D *)SDL_GetPointerProperty(SDL_GetTextureProperties(texture),
			SDL_PROP_TEXTURE_D3D11_TEXTURE_POINTER, nullptr);
		if(!raw || FAILED(device->CreateRenderTargetView(raw, nullptr, &target))
			|| FAILED(device->CreateShaderResourceView(raw, nullptr, &view)))
		{
			clear();
			return false;
		}
		width = w;
		height = h;
		return true;
	}
};

} // namespace

struct PictureEnhancer::Card
{
	ID3D11Device *device = nullptr; // the renderer's; only compared
	ID3D11DeviceContext *context = nullptr;
	ID3D11VertexShader *whole = nullptr;
	ID3D11PixelShader *sharpen = nullptr;
	ID3D11PixelShader *upscale = nullptr;
	ID3D11Buffer *settings = nullptr;
	ID3D11RasterizerState *raster = nullptr;
	// The picture in its own size, enlarged, and sharpened
	Layer original, sized, sharpened;
	SDL_Texture *result = nullptr; // one of the above, if it is still good
	SDL_FRect last_src{};
	Options last_options;

	~Card()
	{
		original.clear();
		sized.clear();
		sharpened.clear();
		drop(raster);
		drop(settings);
		drop(upscale);
		drop(sharpen);
		drop(whole);
		drop(context);
	}

	bool prepare(ID3D11Device *with, std::string &why)
	{
		device = with;
		if(device->GetFeatureLevel() < D3D_FEATURE_LEVEL_10_0)
		{
			why = "the graphics card is too old";
			return false;
		}
		// Part of Windows since 8.1
		HMODULE library = LoadLibraryExW(L"d3dcompiler_47.dll", nullptr, LOAD_LIBRARY_SEARCH_SYSTEM32);
		pD3DCompile compile = library ? (pD3DCompile)(void *)GetProcAddress(library, "D3DCompile") : nullptr;
		if(!compile)
		{
			why = "Windows' shader compiler is missing";
			return false;
		}
		auto build = [&](const char *name, const char *kind) -> ID3DBlob * {
			ID3DBlob *code = nullptr, *errors = nullptr;
			HRESULT hr = compile(kShaders, sizeof(kShaders) - 1, "farplay", nullptr, nullptr, name, kind, D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, &code, &errors);
			if(FAILED(hr))
			{
				LOGW("The \"%s\" shader can't be compiled here: %s", name, errors ? (const char *)errors->GetBufferPointer() : "no reason given");
				drop(code);
			}
			drop(errors);
			return code;
		};
		ID3DBlob *whole_code = build("whole", "vs_4_0"), *sharpen_code = build("sharpen", "ps_4_0"), *upscale_code = build("upscale", "ps_4_0");
		bool ok = whole_code && sharpen_code && upscale_code
			&& SUCCEEDED(device->CreateVertexShader(whole_code->GetBufferPointer(), whole_code->GetBufferSize(), nullptr, &whole))
			&& SUCCEEDED(device->CreatePixelShader(sharpen_code->GetBufferPointer(), sharpen_code->GetBufferSize(), nullptr, &sharpen))
			&& SUCCEEDED(device->CreatePixelShader(upscale_code->GetBufferPointer(), upscale_code->GetBufferSize(), nullptr, &upscale));
		drop(whole_code);
		drop(sharpen_code);
		drop(upscale_code);
		FreeLibrary(library);
		D3D11_BUFFER_DESC buffer = {};
		buffer.ByteWidth = sizeof(ShaderSettings);
		buffer.Usage = D3D11_USAGE_DEFAULT;
		buffer.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
		D3D11_RASTERIZER_DESC rules = {};
		rules.FillMode = D3D11_FILL_SOLID;
		rules.CullMode = D3D11_CULL_NONE;
		rules.DepthClipEnable = TRUE;
		ok = ok && SUCCEEDED(device->CreateBuffer(&buffer, nullptr, &settings)) && SUCCEEDED(device->CreateRasterizerState(&rules, &raster));
		if(!ok)
		{
			why = "the graphics card didn't take the shaders";
			return false;
		}
		device->GetImmediateContext(&context);
		return true;
	}

	void pass(SDL_Renderer *renderer, ID3D11PixelShader *shader, const Layer &from, const Layer &to, const ShaderSettings &values)
	{
		// What the renderer still has queued goes first; it also forgets what it knew
		// about the state of the device
		SDL_FlushRenderer(renderer);

		// It sets these three only once, when it starts, and relies on them
		ID3D11InputLayout *layout = nullptr;
		ID3D11VertexShader *vertex_shader = nullptr;
		ID3D11Buffer *vertex_settings = nullptr;
		context->IAGetInputLayout(&layout);
		context->VSGetShader(&vertex_shader, nullptr, nullptr);
		context->VSGetConstantBuffers(0, 1, &vertex_settings);

		ID3D11ShaderResourceView *nothing[2] = {nullptr, nullptr};
		context->PSSetShaderResources(0, 2, nothing);
		context->OMSetRenderTargets(1, &to.target, nullptr);
		const D3D11_VIEWPORT viewport = {0, 0, (float)to.width, (float)to.height, 0, 1};
		context->RSSetViewports(1, &viewport);
		context->RSSetState(raster);
		context->OMSetBlendState(nullptr, nullptr, 0xffffffff);
		context->UpdateSubresource(settings, 0, nullptr, &values, 0, 0);
		context->IASetInputLayout(nullptr);
		context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
		context->VSSetShader(whole, nullptr, 0);
		context->PSSetShader(shader, nullptr, 0);
		context->PSSetConstantBuffers(0, 1, &settings);
		context->PSSetShaderResources(0, 1, &from.view);
		context->Draw(3, 0);

		context->PSSetShaderResources(0, 2, nothing);
		ID3D11RenderTargetView *no_target = nullptr;
		context->OMSetRenderTargets(1, &no_target, nullptr);
		ID3D11Buffer *no_buffer = nullptr;
		context->PSSetConstantBuffers(0, 1, &no_buffer);
		context->IASetInputLayout(layout);
		context->VSSetShader(vertex_shader, nullptr, 0);
		context->VSSetConstantBuffers(0, 1, &vertex_settings);
		drop(layout);
		drop(vertex_shader);
		drop(vertex_settings);
		SDL_FlushRenderer(renderer); // nothing is queued: only to make it forget once more
	}
};

namespace {

bool draw_into(SDL_Renderer *renderer, const Layer &layer, SDL_Texture *picture, const SDL_FRect *src)
{
	SDL_Texture *before = SDL_GetRenderTarget(renderer);
	if(!SDL_SetRenderTarget(renderer, layer.texture))
		return false;
	bool ok = SDL_RenderTexture(renderer, picture, src, nullptr);
	return SDL_SetRenderTarget(renderer, before) && ok;
}

} // namespace

bool PictureEnhancer::available()
{
	if(failed_)
		return false;
	ID3D11Device *device = device_of(renderer_);
	if(card_ && card_->device == device)
		return true;
	card_.reset();
	if(!device)
		why_ = "the app isn't drawing with Direct3D 11";
	else if(SDL_GetNumberProperty(SDL_GetRendererProperties(renderer_), SDL_PROP_RENDERER_OUTPUT_COLORSPACE_NUMBER, SDL_COLORSPACE_SRGB) != SDL_COLORSPACE_SRGB)
		why_ = "HDR output is on"; // brightness is counted differently there
	else
	{
		card_ = std::make_unique<Card>();
		const Uint64 started = SDL_GetTicks();
		if(card_->prepare(device, why_))
		{
			LOGI("Sharpening and enlarging on the graphics card are ready (%d ms)", (int)(SDL_GetTicks() - started));
			return true;
		}
		card_.reset();
	}
	failed_ = true;
	return false;
}

bool PictureEnhancer::draw(SDL_Texture *picture, const SDL_FRect &src, const SDL_FRect &dst, const Options &options, bool fresh)
{
	if(!picture || !available())
		return false;
	SDL_FRect area;
	area.x = std::round(dst.x);
	area.y = std::round(dst.y);
	area.w = std::round(dst.w);
	area.h = std::round(dst.h);
	if(area.w < 1 || area.h < 1 || area.w > 8192 || area.h > 8192 || src.w < 1 || src.h < 1)
		return SDL_RenderTexture(renderer_, picture, &src, &dst);
	const int w = (int)area.w, h = (int)area.h;
	Card &card = *card_;
	if(fresh || !card.result || card.sized.width != w || card.sized.height != h
		|| !(card.last_options == options) || !SDL_RectsEqualFloat(&card.last_src, &src))
	{
		card.result = nullptr;
		auto fail = [this](const char *what) {
			LOGW("Sharpening on the graphics card failed (%s: %s)", what, SDL_GetError());
			why_ = "it failed during the stream";
			failed_ = true;
			card_.reset();
			return false;
		};
		ShaderSettings values = {{src.x, src.y, src.w, src.h}, {area.w, area.h}, 0, 0};
		if(!card.sized.ensure(renderer_, card.device, w, h))
			return fail("no room for the picture");
		// Shrinking and leaving the size alone are fine as the renderer does them
		if(options.upscale && (area.w > src.w * 1.01f || area.h > src.h * 1.01f))
		{
			float picture_w = 0, picture_h = 0;
			SDL_GetTextureSize(picture, &picture_w, &picture_h);
			if(!card.original.ensure(renderer_, card.device, (int)picture_w, (int)picture_h)
				|| !draw_into(renderer_, card.original, picture, nullptr))
				return fail("drawing the picture");
			card.pass(renderer_, card.upscale, card.original, card.sized, values);
		}
		else if(!draw_into(renderer_, card.sized, picture, &src))
			return fail("drawing the picture");
		SDL_Texture *result = card.sized.texture;
		if(options.sharpen > 0)
		{
			if(!card.sharpened.ensure(renderer_, card.device, w, h))
				return fail("no room for the picture");
			// As strong as sharpening in memory is, where brightness only goes from 16 to 235
			values.gain = (float)std::min(options.sharpen, 100) / 100.0f;
			values.limit = 0.125f * 255.0f / 219.0f;
			card.pass(renderer_, card.sharpen, card.sized, card.sharpened, values);
			result = card.sharpened.texture;
		}
		card.result = result;
		card.last_options = options;
		card.last_src = src;
	}
	return SDL_RenderTexture(renderer_, card.result, nullptr, &area);
}

#else

struct PictureEnhancer::Card
{
};

bool PictureEnhancer::available()
{
	why_ = "it needs Windows and Direct3D 11";
	return false;
}

bool PictureEnhancer::draw(SDL_Texture *, const SDL_FRect &, const SDL_FRect &, const Options &, bool)
{
	return false;
}

#endif

PictureEnhancer::PictureEnhancer(SDL_Renderer *renderer) : renderer_(renderer)
{
}

PictureEnhancer::~PictureEnhancer() = default;

void PictureEnhancer::reset()
{
	card_.reset();
	failed_ = false;
}

} // namespace fp
