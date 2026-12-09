#include "Novot.h"
#include "NovotCore.h"
#include <SceneManager.h>
#include "Core/Timer.h"
#include <Mouse/Mouse.h>
#include <chrono>
#include <Graphic/2D.h>
#include <Backend/Backend.h>

namespace Novot {
	int Init() {
		auto wsize = PropertyManager.GetSettingWindowSize();
		if (CoreBackend::Engine::Init("Novot", static_cast<int>(wsize.x), static_cast<int>(wsize.y)) != 0) {
			return -1;
		}

		SceneManager.Init();

		Setup();

#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
		TimerManager.New(2.0, []() {
			DebuggerUpdate();
			}, -1);
		DebuggerWriteLine("\r\nDebugger initialized.");
#endif
		return 0;
	}

	void End() {
		for (const auto screen : _screenPixelShaderScreens) {
			CoreBackend::Texture::Release(screen);
		}
		_screenPixelShaderScreens.clear();
		_screenPixelShaders.clear();
		ClearScreenShake();
		CoreBackend::Engine::Quit();
	}

	void Update(float dt) {
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
		DebuggerProcessCommands();
#endif
		KeyInput.Update();
		TimerManager.Update(dt);

		if (KeyInput.IsKeyJustPressed(SDL_SCANCODE_F11)) {
			PropertyManager.SwitchWindowMode();
		}
		else if (KeyInput.IsKeyJustPressed(SDL_SCANCODE_ESCAPE)) {
			PropertyManager.ToWindowed();
		}

		const float unscaledDt = dt;
		bool shouldUpdate = not GameState.IsPaused();
		if (GameState.IsStepFrameRequested()) {
			shouldUpdate = true;
			GameState.ConsumeStepFrameRequest();
			dt = PropertyManager.GetFrameInterval();
		}
		else if (GameState.IsPaused()) {
			dt = 0.0f;
		}
		else {
			dt *= GameState.GetTimeScale();
		}

		if (shouldUpdate) {
			Mouse.UpdateMouseEvent();
			SceneManager.Update(dt, unscaledDt);

			for (const auto& effect : _screenPixelShaders) {
				if (effect.constantBufferHandle != -1) {
					CoreBackend::Shader::UpdateConstantBuffer(effect.constantBufferHandle);
				}
			}
		}
	}

	bool Draw() {
		CoreBackend::Drawing::ClearDrawScreen();
		SceneManager.Draw();
		return true;
	}

	void SetBackgroundColor(const Vector3D& color) {
		CoreBackend::Drawing::SetBackgroundColor(
			static_cast<int>(color.x),
			static_cast<int>(color.y),
			static_cast<int>(color.z)
		);
	}

	void SetScreenMaterial(const std::shared_ptr<MV1>& material) {
		_screenMaterial = material;
	}

	void SetScreenShake(const Vector2D& offset) {
		_screenShakeOffset = offset;
	}

	void ClearScreenShake() {
		_screenShakeOffset = Vector2D(0, 0);
	}

	void SetScreenPixelShader(const std::shared_ptr<PixelShader>& shader) {
		_screenPixelShaders.clear();
		if (shader) {
			AddScreenPixelShader(shader);
		}
	}

	void SetConstantBufferToScreenPixelShader(int handle, int slot) {
		if (_screenPixelShaders.empty()) return;
		auto& effect = _screenPixelShaders.back();
		effect.constantBufferHandle = handle;
		effect.constantBufferSlot = slot;
	}

	int AddScreenPixelShader(const std::shared_ptr<PixelShader>& shader) {
		if (not shader) return -1;
		const int id = _nextScreenPixelShaderId++;
		_screenPixelShaders.push_back({
			id,
			shader,
			-1,
			-1
		});
		return id;
	}

	void SetConstantBufferToScreenPixelShader(int shaderId, int handle, int slot) {
		for (auto& effect : _screenPixelShaders) {
			if (effect.id == shaderId) {
				effect.constantBufferHandle = handle;
				effect.constantBufferSlot = slot;
				return;
			}
		}
	}

	void RemoveScreenPixelShader(int shaderId) {
		std::erase_if(_screenPixelShaders, [shaderId](const ScreenPixelShaderEffect& effect) {
			return effect.id == shaderId;
		});
	}

	int StartGame() {
		if (Init() != 0) {
			return -1;
		}

		const float iframe = PropertyManager.GetFrameInterval();
		const Vector2D wsize = PropertyManager.GetSettingWindowSize();
		const int screen = CoreBackend::Drawing::CreateDrawScreen(
			static_cast<int>(wsize.x),
			static_cast<int>(wsize.y)
		);
		if (screen < 0) {
			End();
			return -1;
		}

		float dt = iframe;
		int prevTime = CoreBackend::Clock::Now();
		int currentTime;

		while (CoreBackend::Window::ProcessMessage()) {
			currentTime = CoreBackend::Clock::Now();
			dt += (currentTime - prevTime);
			prevTime = currentTime;
			if (dt < iframe) {
				CoreBackend::Engine::Delay(static_cast<int>(iframe - dt));
				dt = iframe;
			}

			// 更新======
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
			const auto t0 = std::chrono::high_resolution_clock::now();
#endif
			Update(dt / 1000.0f);
#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
			const auto t1 = std::chrono::high_resolution_clock::now();
#endif
			// ======

			// 描画======
			CoreBackend::Drawing::SetDrawScreen(screen);
			if (not Draw()) {
				break;
			}
			CoreBackend::Drawing::SetDrawScreen(0);
			CoreBackend::Drawing::ClearDrawScreen();
			const int shakeX = static_cast<int>(_screenShakeOffset.x);
			const int shakeY = static_cast<int>(_screenShakeOffset.y);
			if (not _screenPixelShaders.empty()) {
				while (_screenPixelShaderScreens.size() + 1 < _screenPixelShaders.size()) {
					const int shaderScreen = CoreBackend::Drawing::CreateDrawScreen(
						static_cast<int>(wsize.x),
						static_cast<int>(wsize.y)
					);
					if (shaderScreen < 0) {
						CoreBackend::Drawing::DeleteDrawScreen(screen);
						End();
						return -1;
					}
					_screenPixelShaderScreens.push_back(shaderScreen);
				}
				int source = screen;
				for (size_t index = 0; index < _screenPixelShaders.size(); ++index) {
					const bool isLast = index + 1 == _screenPixelShaders.size();
					const int destination = isLast
						? 0
						: _screenPixelShaderScreens[index];
					CoreBackend::Drawing::SetDrawScreen(destination);
					CoreBackend::Drawing::ClearDrawScreen();
					const auto& effect = _screenPixelShaders[index];
					if (effect.constantBufferHandle not_eq -1) {
						CoreBackend::Shader::SetConstantBuffer(
							effect.constantBufferHandle,
							effect.constantBufferSlot
						);
					}
					NovotRenderer::DrawGraphShader(
						shakeX,
						shakeY,
						source,
						TRUE,
						effect.shader->GetHandle()
					);
					source = destination;
				}
			}
			else {
				int screenWidth = 0;
				int screenHeight = 0;
				CoreBackend::Texture::Size(screen, &screenWidth, &screenHeight);
				CoreBackend::Drawing::DrawSprite(
					shakeX + screenWidth / 2,
					shakeY + screenHeight / 2,
					screenWidth / 2,
					screenHeight / 2,
					1.0,
					1.0,
					0.0,
					screen,
					1
				);
			}

#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
			const auto t2 = std::chrono::high_resolution_clock::now();

			double updateMs = std::chrono::duration<double, std::milli>(t1 - t0).count();
			double drawMs = std::chrono::duration<double, std::milli>(t2 - t1).count();
			DebuggerRecordFrameTime(updateMs, drawMs);
			if (iframe < updateMs + drawMs) {
				DebuggerWriteLine("[WARN] Frame spike detected: " + std::to_string(updateMs + drawMs) + " ms");
			}
#endif
			CoreBackend::Engine::Present();
			// ======

#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
			DebuggerSetProperty("FPS", std::to_string(static_cast<int>(std::round(1000.0f / dt))));
#endif
			dt = 0.0f;
		}

		CoreBackend::Drawing::DeleteDrawScreen(screen);
		End();
		return 0;
	}
}

int WINAPI WinMain(_In_ HINSTANCE hInstance, _In_opt_ HINSTANCE hPrevInstance, _In_ LPSTR lpCmdLine, _In_ int nCmdShow) {
	return Novot::Main();
}