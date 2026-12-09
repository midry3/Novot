#include "Backend.h"
#include <SDL3/SDL.h>
#include <SDL3_image/SDL_image.h>
#include <SDL3_mixer/SDL_mixer.h>
#include <SDL3_shadercross/SDL_shadercross.h>
#include <SDL3_ttf/SDL_ttf.h>
#include <Debugger/Debugger.h>
#include <algorithm>
#include <array>
#include <atomic>
#include <cctype>
#include <cmath>
#include <cstdlib>
#include <cstdint>
#include <filesystem>
#include <functional>
#include <memory>
#include <string>
#include <unordered_map>
#include <unordered_set>
#include <vector>
#include <Math/Utils.h>

namespace {
	struct TextureEntry {
		SDL_Texture* texture = nullptr;
		int width = 0;
		int height = 0;
		bool renderTarget = false;
	};

	struct FontEntry {
		TTF_Font* font = nullptr;
		TTF_Font* japaneseFallback = nullptr;
	};

	struct TextTextureKey {
		int font = -1;
		unsigned int color = 0;
		std::string text;

		bool operator==(const TextTextureKey&) const = default;
	};

	struct TextTextureKeyHash {
		size_t operator()(const TextTextureKey& key) const {
			size_t hash = std::hash<int>{}(key.font);
			hash ^= std::hash<unsigned int>{}(key.color) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
			hash ^= std::hash<std::string>{}(key.text) + 0x9e3779b9 + (hash << 6) + (hash >> 2);
			return hash;
		}
	};

	struct TextTextureEntry {
		SDL_Texture* texture = nullptr;
		int width = 0;
		int height = 0;
		std::uint64_t lastUsed = 0;
	};

	struct ShaderEntry {
		SDL_GPUShader* shader = nullptr;
		SDL_GPURenderState* renderState = nullptr;
	};

	struct SoundEntry {
		MIX_Audio* audio = nullptr;
		MIX_Track* track = nullptr;
		std::atomic_bool playing = false;
		int volume = 255;
	};

	SDL_Window* window = nullptr;
	SDL_Renderer* renderer = nullptr;
	SDL_GPUDevice* gpuDevice = nullptr;
	MIX_Mixer* mixer = nullptr;
	bool sdlInitialized = false;
	bool mixerInitialized = false;
	bool ttfInitialized = false;
	bool shaderCrossInitialized = false;
	bool shouldQuit = false;
	bool windowed = true;
	int mouseWheel = 0;
	int justInputCharacter = 0;
	int currentDrawScreen = 0;
	int nextTextureHandle = 1;
	int nextFontHandle = 1;
	int nextShaderHandle = 1;
	int nextBufferHandle = 1;
	int nextSoundHandle = 1;
	int currentAlpha = 255;
	int brightnessRed = 255;
	int brightnessGreen = 255;
	int brightnessBlue = 255;
	int backgroundRed = 0;
	int backgroundGreen = 0;
	int backgroundBlue = 0;
	std::unordered_map<int, TextureEntry> textures;
	std::unordered_set<int> renderTargets;
	std::unordered_map<int, FontEntry> fonts;
	std::unordered_map<int, ShaderEntry> shaders;
	std::unordered_map<int, std::vector<Uint8>> constantBuffers;
	std::unordered_map<int, std::vector<Uint8>> updatedConstantBuffers;
	std::unordered_map<int, int> activeConstantBuffers;
	std::unordered_map<int, std::unique_ptr<SoundEntry>> sounds;
	constexpr size_t maxCachedTextTextures = 256;
	std::uint64_t textTextureCacheClock = 0;
	std::unordered_map<TextTextureKey, TextTextureEntry, TextTextureKeyHash> textTextureCache;
	std::unordered_map<std::string, std::string> registeredFontPaths;
	std::unordered_map<std::string, std::string> resolvedFontPaths;
	std::vector<SDL_Texture*> transientTextures;

	void LogSdlError(const char* operation) {
		DebuggerWriteLine(std::string(operation) + ": " + SDL_GetError());
	}

	SDL_Color GetColor(unsigned int color, Uint8 alpha = 255) {
		return SDL_Color{
			static_cast<Uint8>((color >> 16) & 0xff),
			static_cast<Uint8>((color >> 8) & 0xff),
			static_cast<Uint8>(color & 0xff),
			alpha
		};
	}

	SDL_FColor GetFloatColor(unsigned int color, Uint8 alpha = 255) {
		const SDL_Color byteColor = GetColor(color, alpha);
		constexpr float colorScale = 1.0f / 255.0f;
		return SDL_FColor{
			byteColor.r * colorScale,
			byteColor.g * colorScale,
			byteColor.b * colorScale,
			byteColor.a * colorScale
		};
	}

	SDL_Texture* FindTexture(int handle) {
		const auto it = textures.find(handle);
		return it == textures.end() ? nullptr : it->second.texture;
	}

	void DeleteTextTextureCacheForFont(int font) {
		for (auto it = textTextureCache.begin(); it != textTextureCache.end();) {
			if (it->first.font == font) {
				SDL_DestroyTexture(it->second.texture);
				it = textTextureCache.erase(it);
			}
			else {
				++it;
			}
		}
	}

	void ClearTextTextureCache() {
		for (auto& [key, entry] : textTextureCache) {
			SDL_DestroyTexture(entry.texture);
		}
		textTextureCache.clear();
		textTextureCacheClock = 0;
	}

	void EvictOldestTextTexture() {
		if (textTextureCache.empty()) return;
		const auto oldest = std::min_element(
			textTextureCache.begin(),
			textTextureCache.end(),
			[](const auto& left, const auto& right) {
				return left.second.lastUsed < right.second.lastUsed;
			}
		);
		SDL_DestroyTexture(oldest->second.texture);
		textTextureCache.erase(oldest);
	}

	void SetTextureModulation(SDL_Texture* texture, int alpha) {
		if (texture == nullptr) return;
		if (not SDL_SetTextureColorMod(
			texture,
			static_cast<Uint8>(std::clamp(brightnessRed, 0, 255)),
			static_cast<Uint8>(std::clamp(brightnessGreen, 0, 255)),
			static_cast<Uint8>(std::clamp(brightnessBlue, 0, 255)))) {
			LogSdlError("SDL_SetTextureColorMod");
		}
		const int combinedAlpha = std::clamp(currentAlpha * alpha / 255, 0, 255);
		if (not SDL_SetTextureAlphaMod(texture, static_cast<Uint8>(combinedAlpha))) {
			LogSdlError("SDL_SetTextureAlphaMod");
		}
	}

	void DestroyResources() {
		for (auto* texture : transientTextures) {
			SDL_DestroyTexture(texture);
		}
		transientTextures.clear();
		ClearTextTextureCache();

		for (auto& [handle, entry] : sounds) {
			if (entry->track not_eq nullptr) {
				MIX_SetTrackStoppedCallback(entry->track, nullptr, nullptr);
				MIX_StopTrack(entry->track, 0);
				MIX_DestroyTrack(entry->track);
			}
			if (entry->audio not_eq nullptr) {
				MIX_DestroyAudio(entry->audio);
			}
		}
		sounds.clear();

		for (auto& [handle, entry] : fonts) {
			if (entry.font not_eq nullptr) {
				TTF_ClearFallbackFonts(entry.font);
				TTF_CloseFont(entry.font);
			}
			if (entry.japaneseFallback not_eq nullptr) {
				TTF_CloseFont(entry.japaneseFallback);
			}
		}
		fonts.clear();

		for (auto& [handle, entry] : textures) {
			if (entry.texture not_eq nullptr) {
				SDL_DestroyTexture(entry.texture);
			}
		}
		textures.clear();
		renderTargets.clear();

		for (auto& [handle, entry] : shaders) {
			if (entry.renderState not_eq nullptr) {
				SDL_DestroyGPURenderState(entry.renderState);
			}
			if (entry.shader not_eq nullptr && gpuDevice not_eq nullptr) {
				SDL_ReleaseGPUShader(gpuDevice, entry.shader);
			}
		}
		shaders.clear();
		constantBuffers.clear();
		updatedConstantBuffers.clear();
		activeConstantBuffers.clear();
	}

	std::string ResolveFontPath(const char* name) {
		const std::string fontName = name == nullptr ? std::string() : std::string(name);
		const auto registered = registeredFontPaths.find(fontName);
		if (registered not_eq registeredFontPaths.end()) {
			return registered->second;
		}
		const auto resolved = resolvedFontPaths.find(fontName);
		if (resolved not_eq resolvedFontPaths.end()) {
			return resolved->second;
		}

		if (fontName.empty()) {
			const char* windowsDirectory = SDL_getenv("WINDIR");
			const std::filesystem::path fontDirectory = windowsDirectory == nullptr
				? std::filesystem::path("C:\\Windows\\Fonts")
				: std::filesystem::path(windowsDirectory) / "Fonts";
			const std::filesystem::path defaultFont = fontDirectory / "arial.ttf";
			if (std::filesystem::exists(defaultFont)) {
				resolvedFontPaths.emplace(fontName, defaultFont.string());
				return defaultFont.string();
			}
		}

		const std::filesystem::path directPath(fontName);
		if (not fontName.empty() && std::filesystem::exists(directPath)) {
			resolvedFontPaths.emplace(fontName, directPath.string());
			return directPath.string();
		}

		const char* windowsDirectory = SDL_getenv("WINDIR");
		const std::filesystem::path fontDirectory = windowsDirectory == nullptr
			? std::filesystem::path("C:\\Windows\\Fonts")
			: std::filesystem::path(windowsDirectory) / "Fonts";
		std::error_code error;
		for (const auto& entry : std::filesystem::directory_iterator(fontDirectory, error)) {
			if (error) break;
			std::string extension = entry.path().extension().string();
			std::transform(extension.begin(), extension.end(), extension.begin(), [](unsigned char ch) {
				return static_cast<char>(std::tolower(ch));
			});
			if (extension not_eq ".ttf" && extension not_eq ".ttc" && extension not_eq ".otf") continue;

			TTF_Font* candidate = TTF_OpenFont(entry.path().string().c_str(), 12.0f);
			if (candidate == nullptr) continue;
			const char* familyName = TTF_GetFontFamilyName(candidate);
			const bool isMatch = familyName not_eq nullptr && fontName == familyName;
			TTF_CloseFont(candidate);
			if (isMatch) {
				resolvedFontPaths.emplace(fontName, entry.path().string());
				return entry.path().string();
			}
		}
		return {};
	}

	std::string ResolveJapaneseFallbackFontPath() {
		const char* windowsDirectory = SDL_getenv("WINDIR");
		const std::filesystem::path fontDirectory = windowsDirectory == nullptr
			? std::filesystem::path("C:\\Windows\\Fonts")
			: std::filesystem::path(windowsDirectory) / "Fonts";
		constexpr std::array<const char*, 3> candidates = {
			"meiryo.ttc",
			"YuGothM.ttc",
			"msgothic.ttc"
		};
		for (const char* candidate : candidates) {
			const auto path = fontDirectory / candidate;
			if (std::filesystem::exists(path)) {
				return path.string();
			}
		}
		return {};
	}

	void DrawTexture(
		SDL_Texture* texture,
		const SDL_FRect* source,
		int x, int y, int cx, int cy,
		double scaleX, double scaleY, double angle,
		int trans,
		float alpha)
	{
		if (renderer == nullptr || texture == nullptr) return;

		float sourceWidth = 0.0f;
		float sourceHeight = 0.0f;
		if (source not_eq nullptr) {
			sourceWidth = source->w;
			sourceHeight = source->h;
		}
		else {
			const auto textureIt = std::find_if(textures.begin(), textures.end(), [texture](const auto& item) {
				return item.second.texture == texture;
			});
			if (textureIt == textures.end()) return;
			sourceWidth = static_cast<float>(textureIt->second.width);
			sourceHeight = static_cast<float>(textureIt->second.height);
		}

		const bool flipHorizontal = scaleX < 0.0;
		const bool flipVertical = scaleY < 0.0;
		const float width = sourceWidth * static_cast<float>(std::abs(scaleX));
		const float height = sourceHeight * static_cast<float>(std::abs(scaleY));
		const float pivotX = static_cast<float>((flipHorizontal ? sourceWidth - cx : cx) * std::abs(scaleX));
		const float pivotY = static_cast<float>((flipVertical ? sourceHeight - cy : cy) * std::abs(scaleY));
		const SDL_FRect destination{
			static_cast<float>(x) - pivotX,
			static_cast<float>(y) - pivotY,
			width,
			height
		};
		const SDL_FPoint center{ pivotX, pivotY };
		SDL_FlipMode flip = SDL_FLIP_NONE;
		if (flipHorizontal) flip = static_cast<SDL_FlipMode>(flip | SDL_FLIP_HORIZONTAL);
		if (flipVertical) flip = static_cast<SDL_FlipMode>(flip | SDL_FLIP_VERTICAL);

		SetTextureModulation(texture, static_cast<int>(std::clamp(alpha, 0.0f, 1.0f) * 255.0f));
		if (not SDL_SetTextureBlendMode(texture, trans ? SDL_BLENDMODE_BLEND : SDL_BLENDMODE_NONE)) {
			LogSdlError("SDL_SetTextureBlendMode");
		}
		if (not SDL_RenderTextureRotated(
			renderer,
			texture,
			source,
			&destination,
			angle * 180.0 / 3.14159265358979323846,
			&center,
			flip)) {
			LogSdlError("SDL_RenderTextureRotated");
		}
		SDL_SetTextureColorMod(texture, 255, 255, 255);
		SDL_SetTextureAlphaMod(texture, 255);
		SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
	}

	void SDLCALL OnTrackStopped(void* userdata, MIX_Track*) {
		auto* entry = static_cast<SoundEntry*>(userdata);
		if (entry not_eq nullptr) {
			entry->playing = false;
		}
	}
}

namespace CoreBackend {
	int Window::_lastWindowWidth = 1280;
	int Window::_lastWindowHeight = 720;

	int Engine::Init(const char* title, int width, int height) {
		if (renderer not_eq nullptr || window not_eq nullptr) {
			DebuggerWriteLine("SDL3 backend is already initialized.");
			return -1;
		}
		if (not SDL_Init(SDL_INIT_VIDEO | SDL_INIT_EVENTS)) {
			LogSdlError("SDL_Init");
			return -1;
		}
		sdlInitialized = true;

		window = SDL_CreateWindow(title, width, height, SDL_WINDOW_HIGH_PIXEL_DENSITY);
		if (window == nullptr) {
			LogSdlError("SDL_CreateWindow");
			Quit();
			return -1;
		}
		SDL_SetWindowResizable(window, false);

		renderer = SDL_CreateGPURenderer(nullptr, window);
		if (renderer == nullptr) {
			LogSdlError("SDL_CreateGPURenderer");
			Quit();
			return -1;
		}
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
		if (not Debugger::GetInstance().Initialize(window, renderer)) {
			SDL_LogError(SDL_LOG_CATEGORY_APPLICATION, "Could not initialize the ImGui debugger.");
			Quit();
			return -1;
		}
#endif
		gpuDevice = SDL_GetGPURendererDevice(renderer);
		if (gpuDevice == nullptr) {
			LogSdlError("SDL_GetGPURendererDevice");
			Quit();
			return -1;
		}

		if (not SDL_ShaderCross_Init()) {
			LogSdlError("SDL_ShaderCross_Init");
			Quit();
			return -1;
		}
		shaderCrossInitialized = true;

		if (not TTF_Init()) {
			LogSdlError("TTF_Init");
			Quit();
			return -1;
		}
		ttfInitialized = true;

		if (not MIX_Init()) {
			LogSdlError("MIX_Init");
			Quit();
			return -1;
		}
		mixerInitialized = true;
		mixer = MIX_CreateMixerDevice(SDL_AUDIO_DEVICE_DEFAULT_PLAYBACK, nullptr);
		if (mixer == nullptr) {
			LogSdlError("MIX_CreateMixerDevice");
			Quit();
			return -1;
		}

		shouldQuit = false;
		currentDrawScreen = 0;
		Window::SetSize(width, height);
		if (not windowed && not SDL_SetWindowFullscreen(window, true)) {
			LogSdlError("SDL_SetWindowFullscreen");
			Quit();
			return -1;
		}

		SDL_SetRenderLogicalPresentation(renderer, width, height, SDL_LOGICAL_PRESENTATION_LETTERBOX);

		SDL_StartTextInput(window);
		return 0;
	}

	void Engine::Quit() {
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
		Debugger::GetInstance().Shutdown();
#endif
		DestroyResources();
		if (mixer not_eq nullptr) {
			MIX_DestroyMixer(mixer);
			mixer = nullptr;
		}
		if (mixerInitialized) {
			MIX_Quit();
			mixerInitialized = false;
		}
		if (ttfInitialized) {
			TTF_Quit();
			ttfInitialized = false;
		}
		if (shaderCrossInitialized) {
			SDL_ShaderCross_Quit();
			shaderCrossInitialized = false;
		}
		gpuDevice = nullptr;
		if (renderer not_eq nullptr) {
			SDL_DestroyRenderer(renderer);
			renderer = nullptr;
		}
		if (window not_eq nullptr) {
			SDL_DestroyWindow(window);
			window = nullptr;
		}
		if (sdlInitialized) {
			SDL_Quit();
			sdlInitialized = false;
		}
		currentDrawScreen = 0;
		shouldQuit = true;
	}

	bool Engine::ProcessMessage() {
		return Window::ProcessMessage();
	}

	void Engine::Present() {
		if (renderer == nullptr) return;
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
		Debugger::GetInstance().Draw();
#endif
		if (not SDL_RenderPresent(renderer)) {
			LogSdlError("SDL_RenderPresent");
		}
		for (auto* texture : transientTextures) {
			SDL_DestroyTexture(texture);
		}
		transientTextures.clear();
	}

	void Engine::Delay(int milliseconds) {
		if (0 < milliseconds) {
			SDL_Delay(static_cast<Uint32>(milliseconds));
		}
	}

	void Drawing::SetAlphaBlend(int alpha) {
		currentAlpha = std::clamp(alpha, 0, 255);
	}

	void Drawing::SetNoBlend() {
		currentAlpha = 255;
	}

	void Drawing::SetBrightness(int red, int green, int blue) {
		brightnessRed = std::clamp(red, 0, 255);
		brightnessGreen = std::clamp(green, 0, 255);
		brightnessBlue = std::clamp(blue, 0, 255);
	}

	int Drawing::GetBrightnessRed() { return brightnessRed; }
	int Drawing::GetBrightnessGreen() { return brightnessGreen; }
	int Drawing::GetBrightnessBlue() { return brightnessBlue; }

	void Drawing::DrawSprite(int x, int y, int cx, int cy, double sx, double sy, double angle, int handle, int trans) {
		DrawTexture(FindTexture(handle), nullptr, x, y, cx, cy, sx, sy, angle, trans, 1.0f);
	}

	void Drawing::DrawSpriteRegion(
		int x, int y, int sourceX, int sourceY, int width, int height,
		int cx, int cy, double sx, double sy, double angle, int handle, int trans)
	{
		const SDL_FRect source{
			static_cast<float>(sourceX),
			static_cast<float>(sourceY),
			static_cast<float>(width),
			static_cast<float>(height)
		};
		DrawTexture(FindTexture(handle), &source, x, y, cx, cy, sx, sy, angle, trans, 1.0f);
	}

	void Drawing::RenderText(
		int x, int y, double sx, double sy, int, int, double angle,
		unsigned int color, int font, unsigned int, int vertical, const char* text)
	{
		if (renderer == nullptr || fonts.find(font) == fonts.end() || text == nullptr) return;
		const size_t length = SDL_strlen(text);
		const TextTextureKey key{ font, color, std::string(text, length) };
		auto textureIt = textTextureCache.find(key);
		if (textureIt == textTextureCache.end()) {
			const auto fontIt = fonts.find(font);
			SDL_Surface* surface = TTF_RenderText_Blended(fontIt->second.font, text, length, GetColor(color));
			if (surface == nullptr) {
				LogSdlError("TTF_RenderText_Blended");
				return;
			}
			SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, surface);
			const int width = surface->w;
			const int height = surface->h;
			SDL_DestroySurface(surface);
			if (texture == nullptr) {
				LogSdlError("SDL_CreateTextureFromSurface");
				return;
			}

			if (maxCachedTextTextures <= textTextureCache.size()) {
				EvictOldestTextTexture();
			}
			textureIt = textTextureCache.emplace(
				key,
				TextTextureEntry{ texture, width, height, ++textTextureCacheClock }
			).first;
		}
		else {
			textureIt->second.lastUsed = ++textTextureCacheClock;
		}

		const SDL_FRect source{
			0.0f,
			0.0f,
			static_cast<float>(textureIt->second.width),
			static_cast<float>(textureIt->second.height)
		};
		if (vertical) angle += 90.0;
		DrawTexture(textureIt->second.texture, &source, x, y, 0, 0, sx, sy, angle, 1, 1.0f);
	}

	int Drawing::MeasureText(const char* text, int length, int font, int) {
		const auto fontIt = fonts.find(font);
		if (fontIt == fonts.end() || text == nullptr) return 0;
		int width = 0;
		int height = 0;
		if (not TTF_GetStringSize(fontIt->second.font, text, static_cast<size_t>(length), &width, &height)) {
			LogSdlError("TTF_GetStringSize");
			return 0;
		}
		return width;
	}

	int Drawing::FontLineSpace(int font) {
		const auto fontIt = fonts.find(font);
		return fontIt == fonts.end() ? 0 : TTF_GetFontLineSkip(fontIt->second.font);
	}

	int Drawing::CreateTextFont(const char* name, int size, int thickness) {
		if (not ttfInitialized || size <= 0) return -1;
		const std::string path = ResolveFontPath(name);
		if (path.empty()) {
			DebuggerWriteLine(std::string("Could not resolve font: ") + (name == nullptr ? "" : name));
			return -1;
		}
		TTF_Font* font = TTF_OpenFont(path.c_str(), static_cast<float>(size));
		if (font == nullptr) {
			LogSdlError("TTF_OpenFont");
			return -1;
		}
		TTF_SetFontStyle(font, 3 < thickness ? TTF_STYLE_BOLD : TTF_STYLE_NORMAL);
		TTF_Font* japaneseFallback = nullptr;
		const std::string fallbackPath = ResolveJapaneseFallbackFontPath();
		if (!fallbackPath.empty() && fallbackPath != path) {
			japaneseFallback = TTF_OpenFont(fallbackPath.c_str(), static_cast<float>(size));
			if (japaneseFallback == nullptr) {
				LogSdlError("TTF_OpenFont Japanese fallback");
				TTF_CloseFont(font);
				return -1;
			}
			TTF_SetFontStyle(japaneseFallback, 3 < thickness ? TTF_STYLE_BOLD : TTF_STYLE_NORMAL);
			if (!TTF_AddFallbackFont(font, japaneseFallback)) {
				LogSdlError("TTF_AddFallbackFont");
				TTF_CloseFont(japaneseFallback);
				TTF_CloseFont(font);
				return -1;
			}
		}
		const int handle = nextFontHandle++;
		fonts.emplace(handle, FontEntry{ font, japaneseFallback });
		return handle;
	}

	void Drawing::RegisterFont(const char* name, const char* path) {
		if (name == nullptr || path == nullptr) return;
		registeredFontPaths[name] = path;
		resolvedFontPaths.erase(name);
	}

	int Drawing::CreateDrawScreen(int width, int height) {
		if (renderer == nullptr || width <= 0 || height <= 0) return -1;
		SDL_Texture* texture = SDL_CreateTexture(
			renderer,
			SDL_PIXELFORMAT_RGBA32,
			SDL_TEXTUREACCESS_TARGET,
			width,
			height
		);
		if (texture == nullptr) {
			LogSdlError("SDL_CreateTexture");
			return -1;
		}
		SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);
		SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
		const int handle = nextTextureHandle++;
		textures.emplace(handle, TextureEntry{ texture, width, height, true });
		renderTargets.insert(handle);
		return handle;
	}

	bool Drawing::CaptureDrawScreen(int handle, int width, int height) {
		if (renderer == nullptr || width <= 0 || height <= 0) return false;
		const int previousScreen = currentDrawScreen;
		SetDrawScreen(0);
		SDL_Surface* surface = SDL_RenderReadPixels(renderer, nullptr);
		SetDrawScreen(previousScreen);
		if (surface == nullptr) {
			LogSdlError("SDL_RenderReadPixels");
			return false;
		}
		SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, surface);
		const int capturedWidth = surface->w;
		const int capturedHeight = surface->h;
		SDL_DestroySurface(surface);
		if (texture == nullptr) {
			LogSdlError("SDL_CreateTextureFromSurface");
			return false;
		}
		const auto existing = textures.find(handle);
		if (existing == textures.end()) {
			SDL_DestroyTexture(texture);
			return false;
		}
		SDL_DestroyTexture(existing->second.texture);
		existing->second = TextureEntry{ texture, capturedWidth, capturedHeight, false };
		renderTargets.erase(handle);
		return true;
	}

	int Drawing::GetCurrentDrawScreen() {
		return currentDrawScreen;
	}

	int Drawing::GetFrontDrawScreen() {
		return 0;
	}

	void Drawing::ClearDrawScreen(int alpha) {
		if (renderer == nullptr) return;
		SDL_SetGPURenderState(renderer, nullptr);
		SDL_SetRenderDrawColor(
			renderer,
			static_cast<Uint8>(backgroundRed),
			static_cast<Uint8>(backgroundGreen),
			static_cast<Uint8>(backgroundBlue),
			static_cast<Uint8>(std::clamp(alpha, 0, 255))
		);
		if (not SDL_RenderClear(renderer)) {
			LogSdlError("SDL_RenderClear");
		}
	}

	void Drawing::SetDrawScreen(int handle) {
		if (renderer == nullptr) return;
		if (handle == 0) {
			if (not SDL_SetRenderTarget(renderer, nullptr)) {
				LogSdlError("SDL_SetRenderTarget");
				return;
			}
			currentDrawScreen = 0;
			return;
		}
		const auto textureIt = textures.find(handle);
		if (textureIt == textures.end() || renderTargets.find(handle) == renderTargets.end()) {
			DebuggerWriteLine("Invalid SDL render target handle.");
			return;
		}
		if (not SDL_SetRenderTarget(renderer, textureIt->second.texture)) {
			LogSdlError("SDL_SetRenderTarget");
			return;
		}
		currentDrawScreen = handle;
	}

	void Drawing::DeleteDrawScreen(int handle) {
		Texture::Release(handle);
	}

	void Drawing::DeleteFont(int font) {
		const auto fontIt = fonts.find(font);
		if (fontIt == fonts.end()) return;
		DeleteTextTextureCacheForFont(font);
		TTF_ClearFallbackFonts(fontIt->second.font);
		TTF_CloseFont(fontIt->second.font);
		if (fontIt->second.japaneseFallback not_eq nullptr) {
			TTF_CloseFont(fontIt->second.japaneseFallback);
		}
		fonts.erase(fontIt);
	}

	unsigned int Drawing::Color(int red, int green, int blue) {
		return (static_cast<unsigned int>(Clamp(red, 0, 255)) << 16)
			| (static_cast<unsigned int>(Clamp(green, 0, 255)) << 8)
			| static_cast<unsigned int>(Clamp(blue, 0, 255));
	}

	void Drawing::SetBackgroundColor(int red, int green, int blue) {
		backgroundRed = std::clamp(red, 0, 255);
		backgroundGreen = std::clamp(green, 0, 255);
		backgroundBlue = std::clamp(blue, 0, 255);
	}

	void Drawing::DrawLine(int x1, int y1, int x2, int y2, unsigned int color, int thickness) {
		if (renderer == nullptr || thickness <= 0) return;
		SDL_SetGPURenderState(renderer, nullptr);
		const float dx = static_cast<float>(x2 - x1);
		const float dy = static_cast<float>(y2 - y1);
		const float length = std::sqrt(dx * dx + dy * dy);
		if (length <= 0.0f) {
			DrawPoint(x1, y1, thickness, color);
			return;
		}
		const float halfThickness = static_cast<float>(thickness) / 2.0f;
		const float offsetX = -dy / length * halfThickness;
		const float offsetY = dx / length * halfThickness;
		const SDL_FColor drawColor = GetFloatColor(color, static_cast<Uint8>(currentAlpha));
		const SDL_Vertex vertices[] = {
			{ { static_cast<float>(x1) + offsetX, static_cast<float>(y1) + offsetY }, drawColor, { 0.0f, 0.0f } },
			{ { static_cast<float>(x2) + offsetX, static_cast<float>(y2) + offsetY }, drawColor, { 0.0f, 0.0f } },
			{ { static_cast<float>(x2) - offsetX, static_cast<float>(y2) - offsetY }, drawColor, { 0.0f, 0.0f } },
			{ { static_cast<float>(x1) - offsetX, static_cast<float>(y1) - offsetY }, drawColor, { 0.0f, 0.0f } }
		};
		const int indices[] = { 0, 1, 2, 0, 2, 3 };
		if (not SDL_RenderGeometry(renderer, nullptr, vertices, 4, indices, 6)) {
			LogSdlError("SDL_RenderGeometry");
		}
	}

	void Drawing::DrawFilledPolygon(const Vector2D* points, std::size_t count, unsigned int color) {
		if (renderer == nullptr || points == nullptr || count < 3) return;
		SDL_SetGPURenderState(renderer, nullptr);
		SDL_BlendMode previousBlendMode;
		if (not SDL_GetRenderDrawBlendMode(renderer, &previousBlendMode)) {
			LogSdlError("SDL_GetRenderDrawBlendMode");
			return;
		}
		if (not SDL_SetRenderDrawBlendMode(renderer, SDL_BLENDMODE_BLEND)) {
			LogSdlError("SDL_SetRenderDrawBlendMode");
			return;
		}
		std::vector<SDL_Vertex> vertices;
		std::vector<int> indices;
		vertices.reserve(count);
		indices.reserve((count - 2) * 3);
		const SDL_FColor drawColor = GetFloatColor(color, static_cast<Uint8>(currentAlpha));
		for (std::size_t index = 0; index < count; ++index) {
			vertices.push_back({
				{ static_cast<float>(points[index].x), static_cast<float>(points[index].y) },
				drawColor,
				{ 0.0f, 0.0f }
			});
		}
		for (int index = 1; index + 1 < static_cast<int>(count); ++index) {
			indices.push_back(0);
			indices.push_back(index);
			indices.push_back(index + 1);
		}
		if (not SDL_RenderGeometry(
			renderer,
			nullptr,
			vertices.data(),
			static_cast<int>(vertices.size()),
			indices.data(),
			static_cast<int>(indices.size()))) {
			LogSdlError("SDL_RenderGeometry");
		}
		if (not SDL_SetRenderDrawBlendMode(renderer, previousBlendMode)) {
			LogSdlError("SDL_SetRenderDrawBlendMode");
		}
	}

	void Drawing::DrawPoint(int x, int y, int size, unsigned int color) {
		if (renderer == nullptr || size <= 0) return;
		SDL_SetGPURenderState(renderer, nullptr);
		const SDL_FRect rect{
			static_cast<float>(x - size / 2),
			static_cast<float>(y - size / 2),
			static_cast<float>(size),
			static_cast<float>(size)
		};
		const SDL_Color drawColor = GetColor(color, static_cast<Uint8>(currentAlpha));
		SDL_SetRenderDrawColor(renderer, drawColor.r, drawColor.g, drawColor.b, drawColor.a);
		if (not SDL_RenderFillRect(renderer, &rect)) {
			LogSdlError("SDL_RenderFillRect");
		}
	}

	void Drawing::DrawSpriteShader(
		int x, int y, int cx, int cy,
		double sx, double sy, double angle,
		int handle, int trans, int pixelShaderHandle,
		float uMin, float vMin, float uMax, float vMax, float alpha)
	{
		const auto shaderIt = shaders.find(pixelShaderHandle);
		const auto textureIt = textures.find(handle);
		if (renderer == nullptr || shaderIt == shaders.end() || textureIt == textures.end()) return;

		auto* renderState = shaderIt->second.renderState;
		if (not SDL_SetGPURenderState(renderer, renderState)) {
			LogSdlError("SDL_SetGPURenderState");
			return;
		}
		for (const auto& [slot, bufferHandle] : activeConstantBuffers) {
			const auto bufferIt = updatedConstantBuffers.find(bufferHandle);
			if (bufferIt == updatedConstantBuffers.end()) continue;
			if (not SDL_SetGPURenderStateFragmentUniforms(
				renderState,
				static_cast<Uint32>(slot),
				bufferIt->second.data(),
				static_cast<Uint32>(bufferIt->second.size()))) {
				LogSdlError("SDL_SetGPURenderStateFragmentUniforms");
			}
		}

		const float sourceX = uMin * static_cast<float>(textureIt->second.width);
		const float sourceY = vMin * static_cast<float>(textureIt->second.height);
		const float sourceWidth = (uMax - uMin) * static_cast<float>(textureIt->second.width);
		const float sourceHeight = (vMax - vMin) * static_cast<float>(textureIt->second.height);
		const SDL_FRect source{ sourceX, sourceY, sourceWidth, sourceHeight };
		DrawTexture(
			textureIt->second.texture,
			&source,
			x,
			y,
			cx,
			cy,
			sx,
			sy,
			angle,
			trans,
			alpha
		);
		if (not SDL_SetGPURenderState(renderer, nullptr)) {
			LogSdlError("SDL_SetGPURenderState");
		}
	}

	int Texture::Load(const void* data, int size) {
		if (renderer == nullptr || data == nullptr || size <= 0) return -1;
		SDL_IOStream* io = SDL_IOFromConstMem(data, static_cast<size_t>(size));
		if (io == nullptr) {
			LogSdlError("SDL_IOFromConstMem");
			return -1;
		}
		SDL_Surface* surface = IMG_Load_IO(io, true);
		if (surface == nullptr) {
			LogSdlError("IMG_Load_IO");
			return -1;
		}
		SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, surface);
		const int width = surface->w;
		const int height = surface->h;
		SDL_DestroySurface(surface);
		if (texture == nullptr) {
			LogSdlError("SDL_CreateTextureFromSurface");
			return -1;
		}
		SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);
		SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
		const int handle = nextTextureHandle++;
		textures.emplace(handle, TextureEntry{ texture, width, height, false });
		return handle;
	}

	int Texture::LoadDiv(const void* data, int size, int all, int columns, int rows, int width, int height, int* handles) {
		if (renderer == nullptr || data == nullptr || size <= 0 || all <= 0 || columns <= 0 || rows <= 0 ||
			width <= 0 || height <= 0 || handles == nullptr ||
			static_cast<long long>(columns) * rows < static_cast<long long>(all)) {
			return -1;
		}
		SDL_IOStream* io = SDL_IOFromConstMem(data, static_cast<size_t>(size));
		if (io == nullptr) {
			LogSdlError("SDL_IOFromConstMem");
			return -1;
		}
		SDL_Surface* source = IMG_Load_IO(io, true);
		if (source == nullptr) {
			LogSdlError("IMG_Load_IO");
			return -1;
		}
		if (source->w < static_cast<long long>(columns) * width ||
			source->h < static_cast<long long>(rows) * height) {
			SDL_DestroySurface(source);
			DebuggerWriteLine("Sprite sheet frame size is outside the source image.");
			return -1;
		}

		std::vector<int> loadedHandles;
		loadedHandles.reserve(static_cast<size_t>(all));
		for (int index = 0; index < all; ++index) {
			SDL_Surface* frame = SDL_CreateSurface(width, height, source->format);
			if (frame == nullptr) {
				LogSdlError("SDL_CreateSurface");
				break;
			}
			const int sourceX = (index % columns) * width;
			const int sourceY = (index / columns) * height;
			const SDL_Rect sourceRect{ sourceX, sourceY, width, height };
			if (not SDL_BlitSurface(source, &sourceRect, frame, nullptr)) {
				LogSdlError("SDL_BlitSurface");
				SDL_DestroySurface(frame);
				break;
			}
			SDL_Texture* texture = SDL_CreateTextureFromSurface(renderer, frame);
			SDL_DestroySurface(frame);
			if (texture == nullptr) {
				LogSdlError("SDL_CreateTextureFromSurface");
				break;
			}
			SDL_SetTextureScaleMode(texture, SDL_SCALEMODE_NEAREST);
			SDL_SetTextureBlendMode(texture, SDL_BLENDMODE_BLEND);
			const int handle = nextTextureHandle++;
			textures.emplace(handle, TextureEntry{ texture, width, height, false });
			loadedHandles.push_back(handle);
		}
		SDL_DestroySurface(source);
		if (static_cast<int>(loadedHandles.size()) not_eq all) {
			for (const int handle : loadedHandles) {
				Release(handle);
			}
			return -1;
		}
		std::copy(loadedHandles.begin(), loadedHandles.end(), handles);
		return 0;
	}

	void Texture::Release(int handle) {
		const auto textureIt = textures.find(handle);
		if (textureIt == textures.end()) return;
		if (textureIt->second.texture not_eq nullptr) {
			SDL_DestroyTexture(textureIt->second.texture);
		}
		textures.erase(textureIt);
		renderTargets.erase(handle);
		if (currentDrawScreen == handle) {
			Drawing::SetDrawScreen(0);
		}
	}

	int Texture::Size(int handle, int* width, int* height) {
		const auto textureIt = textures.find(handle);
		if (textureIt == textures.end()) return -1;
		if (width not_eq nullptr) *width = textureIt->second.width;
		if (height not_eq nullptr) *height = textureIt->second.height;
		return 0;
	}

	int Sound::Load(const void* data, int size) {
		if (mixer == nullptr || data == nullptr || size <= 0) return -1;
		SDL_IOStream* io = SDL_IOFromConstMem(data, static_cast<size_t>(size));
		if (io == nullptr) {
			LogSdlError("SDL_IOFromConstMem");
			return -1;
		}
		MIX_Audio* audio = MIX_LoadAudio_IO(mixer, io, true, true);
		if (audio == nullptr) {
			LogSdlError("MIX_LoadAudio_IO");
			return -1;
		}
		MIX_Track* track = MIX_CreateTrack(mixer);
		if (track == nullptr) {
			LogSdlError("MIX_CreateTrack");
			MIX_DestroyAudio(audio);
			return -1;
		}
		auto entry = std::make_unique<SoundEntry>();
		entry->audio = audio;
		entry->track = track;
		if (not MIX_SetTrackStoppedCallback(track, OnTrackStopped, entry.get())) {
			LogSdlError("MIX_SetTrackStoppedCallback");
			MIX_DestroyTrack(track);
			MIX_DestroyAudio(audio);
			return -1;
		}
		const int handle = nextSoundHandle++;
		sounds.emplace(handle, std::move(entry));
		return handle;
	}

	void Sound::Play(int handle, bool loop) {
		const auto soundIt = sounds.find(handle);
		if (soundIt == sounds.end()) return;
		auto& entry = *soundIt->second;
		MIX_StopTrack(entry.track, 0);
		if (not MIX_SetTrackAudio(entry.track, entry.audio) ||
			not MIX_SetTrackLoops(entry.track, loop ? -1 : 0) ||
			not MIX_SetTrackGain(entry.track, static_cast<float>(entry.volume) / 255.0f) ||
			not MIX_PlayTrack(entry.track, 0)) {
			LogSdlError("MIX_PlayTrack");
			entry.playing = false;
			return;
		}
		entry.playing = true;
	}

	void Sound::Stop(int handle) {
		const auto soundIt = sounds.find(handle);
		if (soundIt == sounds.end()) return;
		if (not MIX_StopTrack(soundIt->second->track, 0)) {
			LogSdlError("MIX_StopTrack");
		}
		soundIt->second->playing = false;
	}

	void Sound::Release(int handle) {
		const auto soundIt = sounds.find(handle);
		if (soundIt == sounds.end()) return;
		MIX_SetTrackStoppedCallback(soundIt->second->track, nullptr, nullptr);
		MIX_StopTrack(soundIt->second->track, 0);
		MIX_DestroyTrack(soundIt->second->track);
		MIX_DestroyAudio(soundIt->second->audio);
		sounds.erase(soundIt);
	}

	void Sound::SetVolume(int handle, int volume) {
		const auto soundIt = sounds.find(handle);
		if (soundIt == sounds.end()) return;
		auto& entry = *soundIt->second;
		entry.volume = std::clamp(volume, 0, 255);
		if (not MIX_SetTrackGain(entry.track, static_cast<float>(entry.volume) / 255.0f)) {
			LogSdlError("MIX_SetTrackGain");
		}
	}

	bool Sound::IsPlaying(int handle) {
		const auto soundIt = sounds.find(handle);
		return soundIt not_eq sounds.end() && soundIt->second->playing.load();
	}

	int MouseInput::Buttons() {
		if (window == nullptr) return 0;
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
		if (Debugger::GetInstance().WantsMouseCapture()) return 0;
#endif
		return static_cast<int>(SDL_GetMouseState(nullptr, nullptr));
	}

	void MouseInput::Position(int* x, int* y) {
		float mouseX = 0.0f;
		float mouseY = 0.0f;
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
		if (Debugger::GetInstance().WantsMouseCapture()) {
			if (x not_eq nullptr) *x = 0;
			if (y not_eq nullptr) *y = 0;
			return;
		}
#endif
		if (window not_eq nullptr) {
			SDL_GetMouseState(&mouseX, &mouseY);
			if (renderer not_eq nullptr) {
				float renderX = 0.0f;
				float renderY = 0.0f;
				if (SDL_RenderCoordinatesFromWindow(renderer, mouseX, mouseY, &renderX, &renderY)) {
					mouseX = renderX;
					mouseY = renderY;
				}
				else {
					LogSdlError("SDL_RenderCoordinatesFromWindow");
					mouseX = -1.0f;
					mouseY = -1.0f;
				}
			}
		}
		if (x not_eq nullptr) *x = static_cast<int>(mouseX);
		if (y not_eq nullptr) *y = static_cast<int>(mouseY);
	}

	int MouseInput::Wheel() {
		const int wheel = mouseWheel;
		mouseWheel = 0;
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
		if (Debugger::GetInstance().WantsMouseCapture()) return 0;
#endif
		return wheel;
	}

	bool MouseInput::IsLeft(int buttons) { return (buttons & SDL_BUTTON_LMASK) not_eq 0; }
	bool MouseInput::IsRight(int buttons) { return (buttons & SDL_BUTTON_RMASK) not_eq 0; }
	bool MouseInput::IsMiddle(int buttons) { return (buttons & SDL_BUTTON_MMASK) not_eq 0; }

	void Keyboard::State(char* state) {
		if (state == nullptr) return;
		std::fill_n(state, SDL_SCANCODE_COUNT, 0);
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
		if (Debugger::GetInstance().WantsKeyboardCapture()) return;
#endif
		int keyCount = 0;
		const bool* keyState = SDL_GetKeyboardState(&keyCount);
		if (keyState == nullptr) return;
		const int count = (std::min)(keyCount, static_cast<int>(SDL_SCANCODE_COUNT));
		for (int index = 0; index < count; ++index) {
			state[index] = keyState[index] ? 1 : 0;
		}
	}

	int Keyboard::Character() {
		const int character = justInputCharacter;
		justInputCharacter = 0;
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
		if (Debugger::GetInstance().WantsKeyboardCapture()) return 0;
#endif
		return character;
	}

	void Window::SetSize(int width, int height) {
		_lastWindowWidth = width;
		_lastWindowHeight = height;
		if (window not_eq nullptr) {
			SDL_SetWindowSize(window, width, height);
		}
	}

	void Window::Size(int* width, int* height) {
		int currentWidth = _lastWindowWidth;
		int currentHeight = _lastWindowHeight;
		if (window not_eq nullptr) {
			SDL_GetWindowSize(window, &currentWidth, &currentHeight);
		}
		if (width not_eq nullptr) *width = currentWidth;
		if (height not_eq nullptr) *height = currentHeight;
	}

	bool Window::IsWindowed() {
		return windowed;
	}

	void Window::SetMode(bool isWindowed) {
		if (window == nullptr) {
			windowed = isWindowed;
			return;
		}
		if (windowed == isWindowed) return;
		if (isWindowed) {
			if (not SDL_SetWindowFullscreen(window, false)) {
				LogSdlError("SDL_SetWindowFullscreen");
				return;
			}
			SDL_SetWindowSize(window, _lastWindowWidth, _lastWindowHeight);
		}
		else {
			SDL_GetWindowSize(window, &_lastWindowWidth, &_lastWindowHeight);
			if (not SDL_SetWindowFullscreen(window, true)) {
				LogSdlError("SDL_SetWindowFullscreen");
				return;
			}
		}
		windowed = isWindowed;
	}

	bool Window::ProcessMessage() {
		if (window == nullptr) return false;
		mouseWheel = 0;
		justInputCharacter = 0;
		SDL_Event event;
		while (SDL_PollEvent(&event)) {
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
			Debugger::GetInstance().ProcessEvent(&event);
#endif
			switch (event.type) {
			case SDL_EVENT_QUIT:
				shouldQuit = true;
				break;
			case SDL_EVENT_WINDOW_CLOSE_REQUESTED:
				if (event.window.windowID == SDL_GetWindowID(window)) {
					shouldQuit = true;
				}
				break;
			case SDL_EVENT_MOUSE_WHEEL:
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
				if (Debugger::GetInstance().WantsMouseCapture()) {
					break;
				}
#endif
				mouseWheel += static_cast<int>(event.wheel.direction == SDL_MOUSEWHEEL_FLIPPED
					? -event.wheel.y
					: event.wheel.y);
				break;
			case SDL_EVENT_TEXT_INPUT:
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
				if (Debugger::GetInstance().WantsKeyboardCapture()) {
					break;
				}
#endif
				if (justInputCharacter == 0 && event.text.text[0] not_eq '\0') {
					justInputCharacter = static_cast<unsigned char>(event.text.text[0]);
				}
				break;
			default:
				break;
			}
		}
		return not shouldQuit;
	}

	void Display::GetDisplaySize(int* width, int* height) {
		int displayWidth = 0;
		int displayHeight = 0;
		const SDL_DisplayMode* mode = SDL_GetCurrentDisplayMode(SDL_GetPrimaryDisplay());
		if (mode not_eq nullptr) {
			displayWidth = mode->w;
			displayHeight = mode->h;
		}
		if (width not_eq nullptr) *width = displayWidth;
		if (height not_eq nullptr) *height = displayHeight;
	}

	unsigned int Clock::Tick() {
		return static_cast<unsigned int>(SDL_GetTicks());
	}

	int Clock::Now() {
		return static_cast<int>(SDL_GetTicks());
	}

	int Model::Load(const char* path) {
		if (path == nullptr) return -1;
		DebuggerWriteLine("SDL3 backend does not support MV1 model loading.");
		return -1;
	}

	void Model::Release(int) {}

	int Shader::LoadPixel(const char* path) {
		if (renderer == nullptr || gpuDevice == nullptr || path == nullptr) return -1;
		size_t sourceSize = 0;
		auto* source = static_cast<char*>(SDL_LoadFile(path, &sourceSize));
		if (source == nullptr) {
			LogSdlError("SDL_LoadFile");
			return -1;
		}
		const std::filesystem::path shaderPath(path);
		const std::string includeDirectory = shaderPath.parent_path().string();
		SDL_ShaderCross_HLSL_Info hlslInfo{};
		hlslInfo.source = source;
		hlslInfo.entrypoint = "main";
		hlslInfo.include_dir = includeDirectory.c_str();
		hlslInfo.shader_stage = SDL_SHADERCROSS_SHADERSTAGE_FRAGMENT;
		size_t spirvSize = 0;
		void* spirv = SDL_ShaderCross_CompileSPIRVFromHLSL(&hlslInfo, &spirvSize);
		SDL_free(source);
		if (spirv == nullptr) {
			LogSdlError("SDL_ShaderCross_CompileSPIRVFromHLSL");
			return -1;
		}
		auto* metadata = SDL_ShaderCross_ReflectGraphicsSPIRV(
			static_cast<const Uint8*>(spirv),
			spirvSize,
			0
		);
		if (metadata == nullptr) {
			LogSdlError("SDL_ShaderCross_ReflectGraphicsSPIRV");
			SDL_free(spirv);
			return -1;
		}
		SDL_ShaderCross_SPIRV_Info spirvInfo{};
		spirvInfo.bytecode = static_cast<const Uint8*>(spirv);
		spirvInfo.bytecode_size = spirvSize;
		spirvInfo.entrypoint = "main";
		spirvInfo.shader_stage = SDL_SHADERCROSS_SHADERSTAGE_FRAGMENT;
		const SDL_GPUShaderFormat supportedFormats = SDL_GetGPUShaderFormats(gpuDevice);
		SDL_GPUShader* shader = nullptr;
		// SDL_CreateGPURenderer uses DXIL (SM 6.0) on D3D12, whereas SDL_ShaderCross_CompileGraphicsShaderFromSPIRV
		// prefers DXBC (SM 5.1) when both are supported, which fails pipeline creation with a shader model mismatch.
		if ((supportedFormats & (SDL_GPU_SHADERFORMAT_PRIVATE | SDL_GPU_SHADERFORMAT_SPIRV)) == 0 &&
			(supportedFormats & SDL_GPU_SHADERFORMAT_DXIL) not_eq 0)
		{
			size_t dxilSize = 0;
			void* dxil = SDL_ShaderCross_CompileDXILFromSPIRV(&spirvInfo, &dxilSize);
			if (dxil == nullptr) {
				LogSdlError("SDL_ShaderCross_CompileDXILFromSPIRV");
			}
			else {
				SDL_GPUShaderCreateInfo createInfo{};
				createInfo.code = static_cast<const Uint8*>(dxil);
				createInfo.code_size = dxilSize;
				createInfo.entrypoint = "main";
				createInfo.format = SDL_GPU_SHADERFORMAT_DXIL;
				createInfo.stage = SDL_GPU_SHADERSTAGE_FRAGMENT;
				createInfo.num_samplers = metadata->resource_info.num_samplers;
				createInfo.num_storage_textures = metadata->resource_info.num_storage_textures;
				createInfo.num_storage_buffers = metadata->resource_info.num_storage_buffers;
				createInfo.num_uniform_buffers = metadata->resource_info.num_uniform_buffers;
				shader = SDL_CreateGPUShader(gpuDevice, &createInfo);
				SDL_free(dxil);
				if (shader == nullptr) {
					LogSdlError("SDL_CreateGPUShader");
				}
			}
		}
		else {
			shader = SDL_ShaderCross_CompileGraphicsShaderFromSPIRV(
				gpuDevice,
				&spirvInfo,
				&metadata->resource_info,
				0
			);
			if (shader == nullptr) {
				LogSdlError("SDL_ShaderCross_CompileGraphicsShaderFromSPIRV");
			}
		}
		SDL_free(metadata);
		SDL_free(spirv);
		if (shader == nullptr) {
			return -1;
		}
		SDL_GPURenderStateCreateInfo renderStateInfo{};
		renderStateInfo.fragment_shader = shader;
		SDL_GPURenderState* renderState = SDL_CreateGPURenderState(renderer, &renderStateInfo);
		if (renderState == nullptr) {
			LogSdlError("SDL_CreateGPURenderState");
			SDL_ReleaseGPUShader(gpuDevice, shader);
			return -1;
		}
		const int handle = nextShaderHandle++;
		shaders.emplace(handle, ShaderEntry{ shader, renderState });
		return handle;
	}

	void Shader::Release(int handle) {
		const auto shaderIt = shaders.find(handle);
		if (shaderIt == shaders.end()) return;
		if (shaderIt->second.renderState not_eq nullptr) {
			SDL_DestroyGPURenderState(shaderIt->second.renderState);
		}
		if (shaderIt->second.shader not_eq nullptr && gpuDevice not_eq nullptr) {
			SDL_ReleaseGPUShader(gpuDevice, shaderIt->second.shader);
		}
		shaders.erase(shaderIt);
	}

	int Shader::CreateBuffer(std::size_t size) {
		if (size == 0) return -1;
		const int handle = nextBufferHandle++;
		const auto [bufferIt, inserted] = constantBuffers.emplace(handle, std::vector<Uint8>(size));
		if (not inserted) return -1;
		updatedConstantBuffers.emplace(handle, bufferIt->second);
		return handle;
	}

	void* Shader::Buffer(int handle) {
		const auto bufferIt = constantBuffers.find(handle);
		return bufferIt == constantBuffers.end() ? nullptr : bufferIt->second.data();
	}

	void Shader::SetConstantBuffer(int handle, int slot) {
		if (constantBuffers.find(handle) == constantBuffers.end() || slot < 0) return;
		activeConstantBuffers[slot] = handle;
	}

	void Shader::UpdateConstantBuffer(int handle) {
		const auto bufferIt = constantBuffers.find(handle);
		if (bufferIt == constantBuffers.end()) {
			DebuggerWriteLine("Invalid SDL shader constant buffer handle.");
			return;
		}
		updatedConstantBuffers[handle] = bufferIt->second;
	}
}
