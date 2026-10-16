/*
 * RenderInterface_D3D11.h
 *
 * A from-scratch Direct3D 11 render interface for RmlUi 5.x.
 * Converts RmlUi's immediate geometry (vertices + indices) into D3D11
 * draw calls, generates textures from RGBA8 sources, and implements the
 * scissor region + transform interface.
 */
#pragma once

#include <RmlUi/Core/RenderInterface.h>
#include <RmlUi/Core/Matrix4.h>

#include <d3d11.h>
#include <wrl/client.h>

#include <unordered_map>

class RenderInterface_D3D11 : public Rml::RenderInterface
{
public:
	RenderInterface_D3D11() = default;
	~RenderInterface_D3D11() override;

	/**
	 * Creates the D3D11 device, swap chain and shader pipeline.
	 * Also registers itself as the active Rml render interface.
	 */
	bool Initialise(HWND window, int width, int height);

	/** Releases all D3D11 resources. Call after Rml::Shutdown(). */
	void Shutdown();

	/** Clears the back buffer and uploads frame constants. Call before RmlUi's Context::Render(). */
	void BeginFrame();

	/** Presents the rendered frame. Call after Context::Render(). */
	void PresentFrame(bool vsync = true);

	// -- Video backdrop -------------------------------------------------------

	/**
	 * Uploads the next background video frame (see kVideoFrameWidth/Height in
	 * VideoPlayer.h) as a dynamic texture. Lazy-creates the texture +
	 * full-window quad on first use.
	 */
	void SetBackdrop(const unsigned char* bgra_890x500);

	/** Drops the video texture so the photo banner shows again. */
	void ClearBackdrop();

	/**
	 * Draws the backdrop quad. Call between BeginFrame() and Context::Render();
	 * it applies the same pipeline state the UI uses, with an identity transform.
	 */
	void DrawBackdrop();

	// -- Inherited from Rml::RenderInterface ---------------------------------

	void RenderGeometry(Rml::Vertex* vertices, int num_vertices, int* indices, int num_indices, Rml::TextureHandle texture, const Rml::Vector2f& translation) override;

	Rml::CompiledGeometryHandle CompileGeometry(Rml::Vertex* vertices, int num_vertices, int* indices, int num_indices, Rml::TextureHandle texture) override;
	void RenderCompiledGeometry(Rml::CompiledGeometryHandle geometry, const Rml::Vector2f& translation) override;
	void ReleaseCompiledGeometry(Rml::CompiledGeometryHandle geometry) override;

	void EnableScissorRegion(bool enable) override;
	void SetScissorRegion(int x, int y, int width, int height) override;

	bool GenerateTexture(Rml::TextureHandle& texture_handle, const Rml::byte* source, const Rml::Vector2i& source_dimensions) override;
	void ReleaseTexture(Rml::TextureHandle texture) override;

	// Decodes PNG/JPG/ICO files through Windows Imaging Component.
	bool LoadTexture(Rml::TextureHandle& texture_handle, Rml::Vector2i& texture_dimensions, const Rml::String& source) override;

	void SetTransform(const Rml::Matrix4f* transform) override;

private:
	struct CompiledGeometry
	{
		Rml::TextureHandle texture = 0;
		UINT num_indices = 0;
		Microsoft::WRL::ComPtr<ID3D11Buffer> vertex_buffer;
		Microsoft::WRL::ComPtr<ID3D11Buffer> index_buffer;
	};

	// Allocates streaming vertex/index buffers for per-frame geometry.
	bool CreateStreamBuffers();
	bool CreateShaders();
	bool CreatePipelineState();

	// Uploads immediate geometry into the streaming buffers.
	void UploadImmediateGeometry(Rml::Vertex* vertices, int num_vertices, int* indices, int num_indices);

	// Binds everything and issues the indexed draw call.
	void DrawGeometry(Rml::TextureHandle texture, const Rml::Vector2f& translation, int num_indices);

	Microsoft::WRL::ComPtr<ID3D11Device> device;
	Microsoft::WRL::ComPtr<ID3D11DeviceContext> device_context;
	Microsoft::WRL::ComPtr<IDXGISwapChain> swap_chain;
	Microsoft::WRL::ComPtr<ID3D11RenderTargetView> render_target_view;

	Microsoft::WRL::ComPtr<ID3D11VertexShader> vertex_shader;
	Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_shader_textured;
	Microsoft::WRL::ComPtr<ID3D11PixelShader> pixel_shader_coloured;
	Microsoft::WRL::ComPtr<ID3D11InputLayout> input_layout;
	Microsoft::WRL::ComPtr<ID3D11Buffer> frame_constants; // FrameConstants (144 bytes)

	Microsoft::WRL::ComPtr<ID3D11Buffer> stream_vertex_buffer; // dynamic, DEFAULT stride 20 bytes
	Microsoft::WRL::ComPtr<ID3D11Buffer> stream_index_buffer;  // dynamic, 16-bit indices
	UINT stream_vertex_capacity = 0;
	UINT stream_index_capacity = 0;

	Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_state;
	Microsoft::WRL::ComPtr<ID3D11RasterizerState> rasterizer_state_scissor;
	Microsoft::WRL::ComPtr<ID3D11BlendState> blend_state;
	Microsoft::WRL::ComPtr<ID3D11SamplerState> sampler_state;
	Microsoft::WRL::ComPtr<ID3D11DepthStencilState> depth_stencil_state;

	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> white_texture;
	std::unordered_map<Rml::TextureHandle, Microsoft::WRL::ComPtr<ID3D11ShaderResourceView>> textures;

	// Dynamic backdrop texture (video background) + the full-window quad.
	Microsoft::WRL::ComPtr<ID3D11Texture2D> backdrop_texture;
	Microsoft::WRL::ComPtr<ID3D11ShaderResourceView> backdrop_srv;
	Microsoft::WRL::ComPtr<ID3D11Buffer> backdrop_vertex_buffer;
	Microsoft::WRL::ComPtr<ID3D11Buffer> backdrop_index_buffer;

	int viewport_width = 0;
	int viewport_height = 0;

	Rml::Matrix4f frame_projection;
	Rml::Matrix4f frame_transform;
	D3D11_RECT scissor_rect = {};
	bool scissor_enabled = false;
	bool frame_transform_valid = false;
};
