/*
 * RenderInterface_D3D11.cpp
 *
 * A from-scratch Direct3D 11 render interface for RmlUi 5.x.
 *
 * Rendering model (mirrors RmlUi's reference GL3 backend):
 *   - Vertex layout is Rml::Vertex exactly (position.f2, colour.rgba8, texcoord.f2)
 *   - Straight alpha blending: (src.rgb * src.a) sourced, INV_SRC_ALPHA dest
 *   - Top-left origin, y-down; projection = Rml::Matrix4f::ProjectOrtho(0, W, H, 0, near, far)
 *   - Matrices are uploaded raw (column-major) and declared `column_major` in HLSL
 */
#include "RenderInterface_D3D11.h"

#include <d3dcompiler.h>
#include <wincodec.h>

#include <cstring>
#include <cassert>
#include <string>
#include <vector>

#include "Platform.h"
#include "Assets.h"
#include "VideoPlayer.h" // shared backdrop frame dimensions

#pragma comment(lib, "windowscodecs.lib")
#pragma comment(lib, "ole32.lib")

// ---------------------------------------------------------------------------
// Shaders (HLSL, feature level 10 to support WARP and old GPUs)
// ---------------------------------------------------------------------------
static const char* k_vertex_shader_source = R"(
struct VSInput
{
	float2 pos : POSITION;
	float4 colour : COLOR;
	float2 uv : TEXCOORD0;
};

struct PSInput
{
	float4 pos : SV_POSITION;
	float4 colour : COLOR;
	float2 uv : TEXCOORD0;
};

cbuffer FrameConstants : register(b0)
{
	column_major float4x4 projection;
	column_major float4x4 transform;
	float2 translation;
	float2 _padding;
};

PSInput VSMain(VSInput input)
{
	PSInput output;

	float4 p = float4(input.pos + translation, 0.0f, 1.0f);
	p = mul(transform, p);
	output.pos = mul(projection, p);

	output.colour = input.colour;
	output.uv = input.uv;
	return output;
}
)";

static const char* k_pixel_shader_coloured = R"(
struct PSInput
{
	float4 pos : SV_POSITION;
	float4 colour : COLOR;
	float2 uv : TEXCOORD0;
};

float4 PSMain(PSInput input) : SV_Target
{
	return input.colour;
}
)";

static const char* k_pixel_shader_textured = R"(
struct PSInput
{
	float4 pos : SV_POSITION;
	float4 colour : COLOR;
	float2 uv : TEXCOORD0;
};

Texture2D g_texture : register(t0);
SamplerState g_sampler : register(s0);

float4 PSMain(PSInput input) : SV_Target
{
	return g_texture.Sample(g_sampler, input.uv) * input.colour;
}
)";

// 144 bytes: projection(16) + transform(16) + translation(2) + padding(2) floats.
// (Vector2f is initialized explicitly because RmlUi's default constructor is `explicit`.)
struct FrameConstants
{
	Rml::Matrix4f projection;
	Rml::Matrix4f transform;
	Rml::Vector2f translation{0.0f, 0.0f};
	Rml::Vector2f padding{0.0f, 0.0f};
};
static_assert(sizeof(FrameConstants) == 144, "FrameConstants must be 144 bytes");

namespace
{
static Rml::Matrix4f IdentityMatrix()
{
	return Rml::Matrix4f::FromRows(
		Rml::Vector4f(1.f, 0.f, 0.f, 0.f),
		Rml::Vector4f(0.f, 1.f, 0.f, 0.f),
		Rml::Vector4f(0.f, 0.f, 1.f, 0.f),
		Rml::Vector4f(0.f, 0.f, 0.f, 1.f));
}

static bool CompileShader(const char* source, const char* entry, const char* target, ID3DBlob** out_blob)
{
	ID3DBlob* error_blob = nullptr;
	const HRESULT hr = D3DCompile(source, strlen(source), nullptr, nullptr, nullptr, entry, target,
		D3DCOMPILE_PARTIAL_PRECISION | D3DCOMPILE_OPTIMIZATION_LEVEL3, 0, out_blob, &error_blob);
	if (FAILED(hr))
	{
		if (error_blob)
		{
			OutputDebugStringA((const char*)error_blob->GetBufferPointer());
			error_blob->Release();
		}
		return false;
	}
	return true;
}
} // namespace

// ---------------------------------------------------------------------------
// Construction / destruction
// ---------------------------------------------------------------------------
RenderInterface_D3D11::~RenderInterface_D3D11()
{
	Shutdown();
}

bool RenderInterface_D3D11::Initialise(HWND window, int width, int height)
{
	viewport_width = width;
	viewport_height = height;

	// -- Device -------------------------------------------------------------
	const D3D_FEATURE_LEVEL feature_levels[] = { D3D_FEATURE_LEVEL_11_0, D3D_FEATURE_LEVEL_10_1, D3D_FEATURE_LEVEL_10_0 };

	D3D_FEATURE_LEVEL chosen_level = D3D_FEATURE_LEVEL_11_0;
	HRESULT hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_HARDWARE, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
		feature_levels, _countof(feature_levels), D3D11_SDK_VERSION, &device, &chosen_level, &device_context);
	if (FAILED(hr))
	{
		// Fall back to the software rasterizer (WARP) so the launcher always runs.
		hr = D3D11CreateDevice(nullptr, D3D_DRIVER_TYPE_WARP, nullptr, D3D11_CREATE_DEVICE_BGRA_SUPPORT,
			feature_levels, _countof(feature_levels), D3D11_SDK_VERSION, &device, &chosen_level, &device_context);
		if (FAILED(hr))
			return false;
	}

	// -- Swap chain ---------------------------------------------------------
	Microsoft::WRL::ComPtr<IDXGIDevice> dxgi_device;
	Microsoft::WRL::ComPtr<IDXGIAdapter> adapter;
	Microsoft::WRL::ComPtr<IDXGIFactory> factory;
	if (FAILED(device.As(&dxgi_device)) || FAILED(dxgi_device->GetAdapter(&adapter)) || FAILED(adapter->GetParent(IID_PPV_ARGS(&factory))))
		return false;

	DXGI_SWAP_CHAIN_DESC sd = {};
	sd.BufferCount = 2;
	sd.BufferDesc.Width = (UINT)width;
	sd.BufferDesc.Height = (UINT)height;
	sd.BufferDesc.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
	sd.BufferDesc.RefreshRate.Numerator = 0;
	sd.BufferDesc.RefreshRate.Denominator = 1;
	sd.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT;
	sd.OutputWindow = window;
	sd.SampleDesc.Count = 1;
	sd.SampleDesc.Quality = 0;
	sd.Windowed = TRUE;
	sd.SwapEffect = DXGI_SWAP_EFFECT_DISCARD;

	if (FAILED(factory->CreateSwapChain(device.Get(), &sd, &swap_chain)))
		return false;
	factory->MakeWindowAssociation(window, DXGI_MWA_NO_ALT_ENTER);

	// Back buffer render target.
	Microsoft::WRL::ComPtr<ID3D11Texture2D> back_buffer;
	if (FAILED(swap_chain->GetBuffer(0, IID_PPV_ARGS(&back_buffer))))
		return false;
	if (FAILED(device->CreateRenderTargetView(back_buffer.Get(), nullptr, &render_target_view)))
		return false;

	// -- Shaders / pipeline state ------------------------------------------
	if (!CreateShaders() || !CreatePipelineState() || !CreateStreamBuffers())
		return false;

	frame_transform = IdentityMatrix();
	frame_transform_valid = false;
	frame_projection = Rml::Matrix4f::ProjectOrtho(0.f, (float)viewport_width, (float)viewport_height, 0.f, -10000.f, 10000.f);

	return true;
}

void RenderInterface_D3D11::Shutdown()
{
	device_context = nullptr;
	render_target_view = nullptr;
	swap_chain = nullptr;
	vertex_shader = nullptr;
	pixel_shader_textured = nullptr;
	pixel_shader_coloured = nullptr;
	input_layout = nullptr;
	frame_constants = nullptr;
	stream_vertex_buffer = nullptr;
	stream_index_buffer = nullptr;
	rasterizer_state = nullptr;
	rasterizer_state_scissor = nullptr;
	blend_state = nullptr;
	sampler_state = nullptr;
	depth_stencil_state = nullptr;
	white_texture = nullptr;
	textures.clear();
	backdrop_index_buffer = nullptr;
	backdrop_vertex_buffer = nullptr;
	backdrop_srv = nullptr;
	backdrop_texture = nullptr;
	device = nullptr;
}

// ---------------------------------------------------------------------------
// Shader / pipeline creation
// ---------------------------------------------------------------------------
bool RenderInterface_D3D11::CreateShaders()
{
	Microsoft::WRL::ComPtr<ID3DBlob> vs_blob;
	Microsoft::WRL::ComPtr<ID3DBlob> ps_colour_blob;
	Microsoft::WRL::ComPtr<ID3DBlob> ps_texture_blob;

	if (!CompileShader(k_vertex_shader_source, "VSMain", "vs_4_0", vs_blob.GetAddressOf()))
		return false;
	if (!CompileShader(k_pixel_shader_coloured, "PSMain", "ps_4_0", ps_colour_blob.GetAddressOf()))
		return false;
	if (!CompileShader(k_pixel_shader_textured, "PSMain", "ps_4_0", ps_texture_blob.GetAddressOf()))
		return false;

	if (FAILED(device->CreateVertexShader(vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), nullptr, &vertex_shader)))
		return false;
	if (FAILED(device->CreatePixelShader(ps_colour_blob->GetBufferPointer(), ps_colour_blob->GetBufferSize(), nullptr, &pixel_shader_coloured)))
		return false;
	if (FAILED(device->CreatePixelShader(ps_texture_blob->GetBufferPointer(), ps_texture_blob->GetBufferSize(), nullptr, &pixel_shader_textured)))
		return false;

	// Input layout matches Rml::Vertex exactly (stride 20 bytes).
	const D3D11_INPUT_ELEMENT_DESC layout[] = {
		{ "POSITION", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 0, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "COLOR", 0, DXGI_FORMAT_R8G8B8A8_UNORM, 0, 8, D3D11_INPUT_PER_VERTEX_DATA, 0 },
		{ "TEXCOORD", 0, DXGI_FORMAT_R32G32_FLOAT, 0, 12, D3D11_INPUT_PER_VERTEX_DATA, 0 },
	};
	if (FAILED(device->CreateInputLayout(layout, _countof(layout), vs_blob->GetBufferPointer(), vs_blob->GetBufferSize(), &input_layout)))
		return false;

	// Frame constants buffer.
	D3D11_BUFFER_DESC cbd = {};
	cbd.ByteWidth = sizeof(FrameConstants);
	cbd.Usage = D3D11_USAGE_DEFAULT;
	cbd.BindFlags = D3D11_BIND_CONSTANT_BUFFER;
	if (FAILED(device->CreateBuffer(&cbd, nullptr, &frame_constants)))
		return false;

	return true;
}

bool RenderInterface_D3D11::CreatePipelineState()
{
	// Rasterizer: backface culling off, scissor variants.
	D3D11_RASTERIZER_DESC rd = {};
	rd.FillMode = D3D11_FILL_SOLID;
	rd.CullMode = D3D11_CULL_NONE;
	rd.DepthClipEnable = TRUE;
	rd.ScissorEnable = FALSE;
	if (FAILED(device->CreateRasterizerState(&rd, &rasterizer_state)))
		return false;

	rd.ScissorEnable = TRUE;
	if (FAILED(device->CreateRasterizerState(&rd, &rasterizer_state_scissor)))
		return false;

	// Straight alpha blend (SRC_ALPHA, INV_SRC_ALPHA).
	D3D11_BLEND_DESC bd = {};
	bd.RenderTarget[0].BlendEnable = TRUE;
	bd.RenderTarget[0].SrcBlend = D3D11_BLEND_SRC_ALPHA;
	bd.RenderTarget[0].DestBlend = D3D11_BLEND_INV_SRC_ALPHA;
	bd.RenderTarget[0].BlendOp = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[0].SrcBlendAlpha = D3D11_BLEND_SRC_ALPHA;
	bd.RenderTarget[0].DestBlendAlpha = D3D11_BLEND_INV_SRC_ALPHA;
	bd.RenderTarget[0].BlendOpAlpha = D3D11_BLEND_OP_ADD;
	bd.RenderTarget[0].RenderTargetWriteMask = D3D11_COLOR_WRITE_ENABLE_ALL;
	if (FAILED(device->CreateBlendState(&bd, &blend_state)))
		return false;

	// Texture sampler.
	D3D11_SAMPLER_DESC sd = {};
	sd.Filter = D3D11_FILTER_MIN_MAG_MIP_LINEAR;
	sd.AddressU = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.AddressV = D3D11_TEXTURE_ADDRESS_CLAMP;
	sd.AddressW = D3D11_TEXTURE_ADDRESS_CLAMP;
	if (FAILED(device->CreateSamplerState(&sd, &sampler_state)))
		return false;

	// Depth disabled.
	D3D11_DEPTH_STENCIL_DESC dd = {};
	dd.DepthEnable = FALSE;
	dd.StencilEnable = FALSE;
	if (FAILED(device->CreateDepthStencilState(&dd, &depth_stencil_state)))
		return false;

	// 1x1 white texture as a safe fallback when drawing with the textured shader.
	const unsigned char white_px[4] = { 255, 255, 255, 255 };
	D3D11_TEXTURE2D_DESC wtd = {};
	wtd.Width = 1;
	wtd.Height = 1;
	wtd.MipLevels = 1;
	wtd.ArraySize = 1;
	wtd.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	wtd.SampleDesc.Count = 1;
	wtd.Usage = D3D11_USAGE_IMMUTABLE;
	wtd.BindFlags = D3D11_BIND_SHADER_RESOURCE;
	D3D11_SUBRESOURCE_DATA wtd_data = {};
	wtd_data.pSysMem = white_px;
	wtd_data.SysMemPitch = 4;
	Microsoft::WRL::ComPtr<ID3D11Texture2D> white_tex;
	if (FAILED(device->CreateTexture2D(&wtd, &wtd_data, &white_tex)))
		return false;
	if (FAILED(device->CreateShaderResourceView(white_tex.Get(), nullptr, &white_texture)))
		return false;

	return true;
}

bool RenderInterface_D3D11::CreateStreamBuffers()
{
	// Streaming geometry buffers. Stride 20 bytes (Rml::Vertex), indices are 32-bit.
	stream_vertex_capacity = 65536;
	stream_index_capacity = 131072;

	D3D11_BUFFER_DESC vbd = {};
	vbd.ByteWidth = stream_vertex_capacity * 20;
	vbd.Usage = D3D11_USAGE_DYNAMIC;
	vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	vbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(device->CreateBuffer(&vbd, nullptr, &stream_vertex_buffer)))
		return false;

	D3D11_BUFFER_DESC ibd = {};
	ibd.ByteWidth = stream_index_capacity * 4;
	ibd.Usage = D3D11_USAGE_DYNAMIC;
	ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
	ibd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
	if (FAILED(device->CreateBuffer(&ibd, nullptr, &stream_index_buffer)))
		return false;

	return true;
}

// ---------------------------------------------------------------------------
// Frame lifecycle
// ---------------------------------------------------------------------------
void RenderInterface_D3D11::BeginFrame()
{
	if (!device_context || !render_target_view)
		return;

	const float clear_colour[4] = { 0.063f, 0.071f, 0.086f, 1.0f }; // #101216
	device_context->ClearRenderTargetView(render_target_view.Get(), clear_colour);

	D3D11_VIEWPORT viewport = {};
	viewport.Width = (float)viewport_width;
	viewport.Height = (float)viewport_height;
	viewport.MinDepth = 0.0f;
	viewport.MaxDepth = 1.0f;
	device_context->RSSetViewports(1, &viewport);

	device_context->OMSetRenderTargets(1, render_target_view.GetAddressOf(), nullptr);
	device_context->OMSetBlendState(blend_state.Get(), nullptr, 0xFFFFFFFF);
	device_context->OMSetDepthStencilState(depth_stencil_state.Get(), 0);
	device_context->RSSetState(rasterizer_state.Get());

	device_context->IASetPrimitiveTopology(D3D11_PRIMITIVE_TOPOLOGY_TRIANGLELIST);
	device_context->IASetInputLayout(input_layout.Get());
	device_context->VSSetShader(vertex_shader.Get(), nullptr, 0);

	frame_projection = Rml::Matrix4f::ProjectOrtho(0.f, (float)viewport_width, (float)viewport_height, 0.f, -10000.f, 10000.f);
	if (!frame_transform_valid)
		frame_transform = IdentityMatrix();
}

void RenderInterface_D3D11::PresentFrame(bool vsync)
{
	if (swap_chain)
		swap_chain->Present(vsync ? 1 : 0, 0);
}

// ---------------------------------------------------------------------------
// Rml::RenderInterface geometry
// ---------------------------------------------------------------------------
void RenderInterface_D3D11::RenderGeometry(Rml::Vertex* vertices, int num_vertices, int* indices, int num_indices, Rml::TextureHandle texture, const Rml::Vector2f& translation)
{
	if (num_vertices <= 0 || num_indices <= 0 || !device_context)
		return;

	UploadImmediateGeometry(vertices, num_vertices, indices, num_indices);
	DrawGeometry(texture, translation, num_indices);
}

Rml::CompiledGeometryHandle RenderInterface_D3D11::CompileGeometry(Rml::Vertex* vertices, int num_vertices, int* indices, int num_indices, Rml::TextureHandle texture)
{
	if (num_vertices <= 0 || num_indices <= 0)
		return 0;

	CompiledGeometry* data = new CompiledGeometry();
	data->texture = texture;
	data->num_indices = (UINT)num_indices;

	D3D11_BUFFER_DESC vbd = {};
	vbd.ByteWidth = (UINT)(num_vertices * sizeof(Rml::Vertex));
	vbd.Usage = D3D11_USAGE_IMMUTABLE;
	vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
	D3D11_SUBRESOURCE_DATA vsd = {};
	vsd.pSysMem = vertices;
	if (FAILED(device->CreateBuffer(&vbd, &vsd, &data->vertex_buffer)))
	{
		delete data;
		return 0;
	}

	D3D11_BUFFER_DESC ibd = {};
	ibd.ByteWidth = (UINT)(num_indices * sizeof(int));
	ibd.Usage = D3D11_USAGE_IMMUTABLE;
	ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
	D3D11_SUBRESOURCE_DATA isd = {};
	isd.pSysMem = indices;
	if (FAILED(device->CreateBuffer(&ibd, &isd, &data->index_buffer)))
	{
		delete data;
		return 0;
	}

	return (Rml::CompiledGeometryHandle)data;
}

void RenderInterface_D3D11::RenderCompiledGeometry(Rml::CompiledGeometryHandle geometry, const Rml::Vector2f& translation)
{
	const CompiledGeometry* data = (const CompiledGeometry*)geometry;
	if (!data || !data->vertex_buffer || !device_context)
		return;

	const UINT stride = sizeof(Rml::Vertex);
	const UINT offset = 0;
	device_context->IASetVertexBuffers(0, 1, data->vertex_buffer.GetAddressOf(), &stride, &offset);
	device_context->IASetIndexBuffer(data->index_buffer.Get(), DXGI_FORMAT_R32_UINT, 0);
	DrawGeometry(data->texture, translation, (int)data->num_indices);
}

void RenderInterface_D3D11::ReleaseCompiledGeometry(Rml::CompiledGeometryHandle geometry)
{
	const CompiledGeometry* data = (const CompiledGeometry*)geometry;
	if (data)
		delete data;
}

void RenderInterface_D3D11::UploadImmediateGeometry(Rml::Vertex* vertices, int num_vertices, int* indices, int num_indices)
{
	// Resize streaming buffers if needed.
	if ((UINT)num_vertices > stream_vertex_capacity)
	{
		stream_vertex_capacity = (UINT)num_vertices;
		D3D11_BUFFER_DESC vbd = {};
		vbd.ByteWidth = stream_vertex_capacity * 20;
		vbd.Usage = D3D11_USAGE_DYNAMIC;
		vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		vbd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		device->CreateBuffer(&vbd, nullptr, &stream_vertex_buffer);
	}
	if ((UINT)num_indices > stream_index_capacity)
	{
		stream_index_capacity = (UINT)num_indices;
		D3D11_BUFFER_DESC ibd = {};
		ibd.ByteWidth = stream_index_capacity * 4;
		ibd.Usage = D3D11_USAGE_DYNAMIC;
		ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
		ibd.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		device->CreateBuffer(&ibd, nullptr, &stream_index_buffer);
	}

	D3D11_MAPPED_SUBRESOURCE mapped = {};
	device_context->Map(stream_vertex_buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
	std::memcpy(mapped.pData, vertices, (size_t)num_vertices * sizeof(Rml::Vertex));
	device_context->Unmap(stream_vertex_buffer.Get(), 0);

	device_context->Map(stream_index_buffer.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped);
	std::memcpy(mapped.pData, indices, (size_t)num_indices * sizeof(int));
	device_context->Unmap(stream_index_buffer.Get(), 0);

	const UINT stride = sizeof(Rml::Vertex);
	const UINT offset = 0;
	device_context->IASetVertexBuffers(0, 1, stream_vertex_buffer.GetAddressOf(), &stride, &offset);
	device_context->IASetIndexBuffer(stream_index_buffer.Get(), DXGI_FORMAT_R32_UINT, 0);
}

void RenderInterface_D3D11::DrawGeometry(Rml::TextureHandle texture, const Rml::Vector2f& translation, int num_indices)
{
	// Upload frame constants for this geometry.
	FrameConstants fc = {};
	fc.projection = frame_projection;
	fc.transform = frame_transform;
	fc.translation = translation;
	device_context->UpdateSubresource(frame_constants.Get(), 0, nullptr, &fc, 0, 0);
	device_context->VSSetConstantBuffers(0, 1, frame_constants.GetAddressOf());

	// Select textured or plain-colour shader.
	ID3D11ShaderResourceView* srv = nullptr;
	if (texture != 0)
	{
		const auto it = textures.find(texture);
		if (it != textures.end())
			srv = it->second.Get();
	}

	if (srv)
	{
		device_context->PSSetShader(pixel_shader_textured.Get(), nullptr, 0);
		device_context->PSSetShaderResources(0, 1, &srv);
		device_context->PSSetSamplers(0, 1, sampler_state.GetAddressOf());
	}
	else
	{
		srv = white_texture.Get();
		device_context->PSSetShader(pixel_shader_coloured.Get(), nullptr, 0);
		device_context->PSSetShaderResources(0, 1, &srv);
	}

	device_context->DrawIndexed((UINT)num_indices, 0, 0);
}

// ---------------------------------------------------------------------------
// Rml::RenderInterface scissor + transform
// ---------------------------------------------------------------------------
void RenderInterface_D3D11::EnableScissorRegion(bool enable)
{
	scissor_enabled = enable;
	if (!device_context)
		return;

	if (enable)
	{
		device_context->RSSetState(rasterizer_state_scissor.Get());
		device_context->RSSetScissorRects(1, &scissor_rect);
	}
	else
	{
		device_context->RSSetState(rasterizer_state.Get());
	}
}

void RenderInterface_D3D11::SetScissorRegion(int x, int y, int width, int height)
{
	scissor_rect.left = x;
	scissor_rect.top = y;
	scissor_rect.right = x + width;
	scissor_rect.bottom = y + height;

	if (scissor_enabled && device_context)
		device_context->RSSetScissorRects(1, &scissor_rect);
}

void RenderInterface_D3D11::SetTransform(const Rml::Matrix4f* transform)
{
	frame_transform = transform ? *transform : IdentityMatrix();
	frame_transform_valid = (transform != nullptr);
}

// ---------------------------------------------------------------------------
// Rml::RenderInterface textures
// ---------------------------------------------------------------------------
bool RenderInterface_D3D11::GenerateTexture(Rml::TextureHandle& texture_handle, const Rml::byte* source, const Rml::Vector2i& source_dimensions)
{
	if (!source || source_dimensions.x <= 0 || source_dimensions.y <= 0)
		return false;

	Microsoft::WRL::ComPtr<ID3D11Texture2D> texture;
	D3D11_TEXTURE2D_DESC td = {};
	td.Width = (UINT)source_dimensions.x;
	td.Height = (UINT)source_dimensions.y;
	td.MipLevels = 1;
	td.ArraySize = 1;
	td.Format = DXGI_FORMAT_R8G8B8A8_UNORM;
	td.SampleDesc.Count = 1;
	td.Usage = D3D11_USAGE_DEFAULT;
	td.BindFlags = D3D11_BIND_SHADER_RESOURCE;

	D3D11_SUBRESOURCE_DATA init_data = {};
	init_data.pSysMem = source;
	init_data.SysMemPitch = (UINT)source_dimensions.x * 4;
	if (FAILED(device->CreateTexture2D(&td, &init_data, &texture)))
		return false;

	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> srv;
	if (FAILED(device->CreateShaderResourceView(texture.Get(), nullptr, &srv)))
		return false;

	texture_handle = (Rml::TextureHandle)srv.Get();
	srv->AddRef(); // Kept alive in `textures`
	textures[texture_handle] = srv;
	return true;
}

void RenderInterface_D3D11::ReleaseTexture(Rml::TextureHandle texture)
{
	const auto it = textures.find(texture);
	if (it != textures.end())
	{
		if (it->second)
			it->second->Release(); // balances the AddRef above
		textures.erase(it);
	}
}

// ---------------------------------------------------------------------------
// File textures (PNG/JPG/ICO) via Windows Imaging Component
// ---------------------------------------------------------------------------
namespace {

std::string FileName(const std::string& path)
{
	const std::string::size_type slash = path.find_last_of("\\/");
	return slash == std::string::npos ? path : path.substr(slash + 1);
}

// Decodes an image to tightly-packed, straight-alpha RGBA8 (the layout the
// R8G8B8A8_UNORM texture and the straight-alpha blend state expect).
bool DecodeImage(const std::string& path, int& out_width, int& out_height, std::vector<Rml::byte>& out_pixels)
{
	using Microsoft::WRL::ComPtr;

	ComPtr<IWICImagingFactory> factory;
	if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
		return false;

	const std::wstring wide_path = se::ToWide(path);
	ComPtr<IWICBitmapDecoder> decoder;
	if (FAILED(factory->CreateDecoderFromFilename(wide_path.c_str(), nullptr, GENERIC_READ, WICDecodeMetadataCacheOnDemand, &decoder)))
		return false;

	ComPtr<IWICBitmapFrameDecode> frame;
	if (FAILED(decoder->GetFrame(0, &frame)))
		return false;

	UINT width = 0;
	UINT height = 0;
	if (FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0)
		return false;

	ComPtr<IWICFormatConverter> converter;
	if (FAILED(factory->CreateFormatConverter(&converter)))
		return false;
	if (FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone, nullptr, 0.0, WICBitmapPaletteTypeCustom)))
		return false;

	const UINT stride = width * 4;
	out_pixels.resize(static_cast<std::size_t>(stride) * height);
	if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(out_pixels.size()), out_pixels.data())))
		return false;

	out_width = static_cast<int>(width);
	out_height = static_cast<int>(height);
	return true;
}

bool DecodeImage(const std::vector<unsigned char>& bytes, int& out_width, int& out_height,
	std::vector<Rml::byte>& out_pixels)
{
	using Microsoft::WRL::ComPtr;
	if (bytes.empty() || bytes.size() > MAXDWORD)
		return false;

	ComPtr<IWICImagingFactory> factory;
	if (FAILED(CoCreateInstance(CLSID_WICImagingFactory, nullptr, CLSCTX_INPROC_SERVER, IID_PPV_ARGS(&factory))))
		return false;
	ComPtr<IWICStream> stream;
	if (FAILED(factory->CreateStream(&stream)) ||
		FAILED(stream->InitializeFromMemory(const_cast<BYTE*>(bytes.data()), static_cast<DWORD>(bytes.size()))))
		return false;
	ComPtr<IWICBitmapDecoder> decoder;
	if (FAILED(factory->CreateDecoderFromStream(stream.Get(), nullptr, WICDecodeMetadataCacheOnDemand, &decoder)))
		return false;
	ComPtr<IWICBitmapFrameDecode> frame;
	if (FAILED(decoder->GetFrame(0, &frame)))
		return false;

	UINT width = 0;
	UINT height = 0;
	if (FAILED(frame->GetSize(&width, &height)) || width == 0 || height == 0)
		return false;
	ComPtr<IWICFormatConverter> converter;
	if (FAILED(factory->CreateFormatConverter(&converter)) ||
		FAILED(converter->Initialize(frame.Get(), GUID_WICPixelFormat32bppRGBA, WICBitmapDitherTypeNone,
			nullptr, 0.0, WICBitmapPaletteTypeCustom)))
		return false;

	const UINT stride = width * 4;
	out_pixels.resize(static_cast<std::size_t>(stride) * height);
	if (FAILED(converter->CopyPixels(nullptr, stride, static_cast<UINT>(out_pixels.size()), out_pixels.data())))
		return false;
	out_width = static_cast<int>(width);
	out_height = static_cast<int>(height);
	return true;
}

} // namespace

bool RenderInterface_D3D11::LoadTexture(Rml::TextureHandle& texture_handle, Rml::Vector2i& texture_dimensions, const Rml::String& source)
{
	std::vector<unsigned char> embedded;
	if (se::ReadAsset(source, embedded))
	{
		int width = 0;
		int height = 0;
		std::vector<Rml::byte> pixels;
		if (DecodeImage(embedded, width, height, pixels))
		{
			const Rml::Vector2i dimensions(width, height);
			if (!GenerateTexture(texture_handle, pixels.data(), dimensions))
				return false;
			texture_dimensions = dimensions;
			return true;
		}
	}

	// RmlUi resolves element/decorator image paths against the document, but a
	// hand-written or relative path may still arrive here. Try the source as
	// given, then try the legacy on-disk locations used by development builds.
	std::vector<std::string> candidates;
	candidates.push_back(source);
	const std::string file_name = FileName(source);
	const std::string exe_dir = se::ExeDirectory();
	candidates.push_back(exe_dir + "/SELauncher/ui/" + file_name);
	candidates.push_back(exe_dir + "/" + file_name);

	for (const std::string& candidate : candidates)
	{
		if (!se::FileExists(candidate))
			continue;

		int width = 0;
		int height = 0;
		std::vector<Rml::byte> pixels;
		if (!DecodeImage(candidate, width, height, pixels))
			continue;

		const Rml::Vector2i dimensions(width, height);
		if (!GenerateTexture(texture_handle, pixels.data(), dimensions))
			return false;

		texture_dimensions = dimensions;
		return true;
	}

	return false;
}

// ---------------------------------------------------------------------------
// Video backdrop
// ---------------------------------------------------------------------------
void RenderInterface_D3D11::SetBackdrop(const unsigned char* bgra_890x500)
{
	if (!device || !device_context || !bgra_890x500)
		return;

	// Lazy-create the dynamic backdrop texture + SRV. The texture matches the
	// video frame exactly: it is uploaded from an 890x500 BGRA buffer, so a
	// viewport-sized texture (a larger window) would read past the end of that
	// buffer. One video pixel is one window pixel, and the quad samples it 1:1.
	if (!backdrop_texture)
	{
		D3D11_TEXTURE2D_DESC td = {};
		td.Width = (UINT)se::kVideoFrameWidth;
		td.Height = (UINT)se::kVideoFrameHeight;
		td.MipLevels = 1;
		td.ArraySize = 1;
		td.Format = DXGI_FORMAT_B8G8R8A8_UNORM;
		td.SampleDesc.Count = 1;
		td.Usage = D3D11_USAGE_DYNAMIC;
		td.BindFlags = D3D11_BIND_SHADER_RESOURCE;
		td.CPUAccessFlags = D3D11_CPU_ACCESS_WRITE;
		if (FAILED(device->CreateTexture2D(&td, nullptr, &backdrop_texture)))
			return;
		if (FAILED(device->CreateShaderResourceView(backdrop_texture.Get(), nullptr, &backdrop_srv)))
		{
			backdrop_texture = nullptr;
			return;
		}
	}

	const UINT pitch = (UINT)se::kVideoFrameWidth * 4;
	D3D11_MAPPED_SUBRESOURCE mapped = {};
	if (FAILED(device_context->Map(backdrop_texture.Get(), 0, D3D11_MAP_WRITE_DISCARD, 0, &mapped)))
		return;

	const unsigned char* src = bgra_890x500;
	unsigned char* dst = static_cast<unsigned char*>(mapped.pData);
	for (UINT row = 0; row < (UINT)se::kVideoFrameHeight; ++row)
	{
		std::memcpy(dst, src, pitch);
		src += pitch;
		dst += mapped.RowPitch;
	}
	device_context->Unmap(backdrop_texture.Get(), 0);
}

void RenderInterface_D3D11::ClearBackdrop()
{
	backdrop_srv = nullptr;
	backdrop_texture = nullptr;
}

void RenderInterface_D3D11::DrawBackdrop()
{
	if (!device || !device_context || !backdrop_srv)
		return;

	// Static full-window quad in the Rml::Vertex layout (stride 20 bytes).
	if (!backdrop_vertex_buffer)
	{
		const Rml::Vertex quad[4] = {
			{ Rml::Vector2f(0.f, 0.f), Rml::Colourb(255, 255, 255, 255), Rml::Vector2f(0.f, 0.f) },
			{ Rml::Vector2f((float)viewport_width, 0.f), Rml::Colourb(255, 255, 255, 255), Rml::Vector2f(1.f, 0.f) },
			{ Rml::Vector2f(0.f, (float)viewport_height), Rml::Colourb(255, 255, 255, 255), Rml::Vector2f(0.f, 1.f) },
			{ Rml::Vector2f((float)viewport_width, (float)viewport_height), Rml::Colourb(255, 255, 255, 255), Rml::Vector2f(1.f, 1.f) },
		};
		const UINT indices[6] = { 0, 1, 2, 1, 3, 2 };

		D3D11_BUFFER_DESC vbd = {};
		vbd.ByteWidth = sizeof(quad);
		vbd.Usage = D3D11_USAGE_IMMUTABLE;
		vbd.BindFlags = D3D11_BIND_VERTEX_BUFFER;
		D3D11_SUBRESOURCE_DATA vsd = {};
		vsd.pSysMem = quad;
		if (FAILED(device->CreateBuffer(&vbd, &vsd, &backdrop_vertex_buffer)))
			return;

		D3D11_BUFFER_DESC ibd = {};
		ibd.ByteWidth = sizeof(indices);
		ibd.Usage = D3D11_USAGE_IMMUTABLE;
		ibd.BindFlags = D3D11_BIND_INDEX_BUFFER;
		D3D11_SUBRESOURCE_DATA isd = {};
		isd.pSysMem = indices;
		if (FAILED(device->CreateBuffer(&ibd, &isd, &backdrop_index_buffer)))
			return;
	}

	// Same constants as a RmlUi draw at the origin: identity transform, and
	// the projection BeginFrame() uploaded. BeginFrame() already reset the
	// rasterizer to the non-scissor state, so the quad paints the whole window.
	FrameConstants fc = {};
	fc.projection = frame_projection;
	fc.transform = frame_transform;
	fc.translation = Rml::Vector2f(0.f, 0.f);
	device_context->UpdateSubresource(frame_constants.Get(), 0, nullptr, &fc, 0, 0);
	device_context->VSSetConstantBuffers(0, 1, frame_constants.GetAddressOf());

	ID3D11ShaderResourceView* srv = backdrop_srv.Get();
	device_context->PSSetShader(pixel_shader_textured.Get(), nullptr, 0);
	device_context->PSSetShaderResources(0, 1, &srv);
	device_context->PSSetSamplers(0, 1, sampler_state.GetAddressOf());

	const UINT stride = sizeof(Rml::Vertex);
	const UINT offset = 0;
	device_context->IASetVertexBuffers(0, 1, backdrop_vertex_buffer.GetAddressOf(), &stride, &offset);
	device_context->IASetIndexBuffer(backdrop_index_buffer.Get(), DXGI_FORMAT_R32_UINT, 0);
	device_context->IASetInputLayout(input_layout.Get());
	device_context->VSSetShader(vertex_shader.Get(), nullptr, 0);

	device_context->DrawIndexed(6, 0, 0);
}
