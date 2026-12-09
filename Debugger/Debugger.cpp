#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
#include "Debugger.h"

#include <Asset/AssetManager.h>
#include <Asset/Sound/SoundManager.h>
#include <GameState.h>
#include <PropertyManager.h>
#include <Scene.h>
#include <SceneManager.h>
#include <SDL3/SDL.h>
#include <Windows.h>
#include <psapi.h>

#include <imgui_impl_sdl3.h>
#include <imgui_impl_sdlrenderer3.h>
#include <imgui.h>
#include <imgui_internal.h>

#include <algorithm>
#include <cctype>
#include <cmath>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <memory>
#include <sstream>
#include <typeinfo>
#include <utility>

namespace {
	ImGuiStyle baseStyle;

	void* ReadDebuggerSettingsOpen(ImGuiContext*, ImGuiSettingsHandler* handler, const char*) {
		return handler->UserData;
	}

	void ReadDebuggerSettingsLine(ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line) {
		constexpr const char* settingPrefix = "UiScale=";
		const size_t prefixLength = std::strlen(settingPrefix);
		if (entry == nullptr or line == nullptr or std::strncmp(line, settingPrefix, prefixLength) not_eq 0) {
			return;
		}

		char* end = nullptr;
		const float scale = std::strtof(line + prefixLength, &end);
		if (end not_eq line + prefixLength and *end == '\0' and std::isfinite(scale)) {
			*static_cast<float*>(entry) = (std::clamp)(scale, 0.75f, 2.0f);
		}
	}

	void WriteDebuggerSettings(ImGuiContext*, ImGuiSettingsHandler* handler, ImGuiTextBuffer* output) {
		const float scale = *static_cast<float*>(handler->UserData);
		output->appendf("[NovotDebugger][Settings]\nUiScale=%.3f\n\n", scale);
	}

	void ReadDebuggerVisibilityLine(ImGuiContext*, ImGuiSettingsHandler*, void* entry, const char* line) {
		constexpr const char* settingPrefix = "Visible=";
		const size_t prefixLength = std::strlen(settingPrefix);
		if (entry == nullptr or line == nullptr or std::strncmp(line, settingPrefix, prefixLength) not_eq 0) {
			return;
		}

		const char* value = line + prefixLength;
		if ((value[0] == '0' or value[0] == '1') and value[1] == '\0') {
			*static_cast<bool*>(entry) = value[0] == '1';
		}
	}

	void WriteDebuggerVisibilitySettings(ImGuiContext*, ImGuiSettingsHandler* handler, ImGuiTextBuffer* output) {
		const bool visible = *static_cast<bool*>(handler->UserData);
		output->appendf("[NovotDebuggerVisibility][Settings]\nVisible=%d\n\n", visible ? 1 : 0);
	}

	std::uint64_t FileTimeToUInt64(const FILETIME& time) {
		ULARGE_INTEGER value{};
		value.LowPart = time.dwLowDateTime;
		value.HighPart = time.dwHighDateTime;
		return value.QuadPart;
	}

	std::string ToLower(std::string value) {
		std::transform(value.begin(), value.end(), value.begin(), [](unsigned char ch) {
			return static_cast<char>(std::tolower(ch));
		});
		return value;
	}

	template<size_t N>
	void CopyToBuffer(char (&buffer)[N], const std::string& value) {
		const size_t count = (std::min)(value.size(), N - 1);
		std::memcpy(buffer, value.data(), count);
		buffer[count] = '\0';
	}

	double FindNiceMaximum(const std::vector<double>& values, double minimum = 0.0) {
		double maximum = minimum;
		for (const double value : values) {
			maximum = (std::max)(maximum, value);
		}
		if (maximum <= 0.0) {
			return 1.0;
		}

		const double magnitude = std::pow(10.0, std::floor(std::log10(maximum)));
		const double normalized = maximum / magnitude;
		const double step = normalized <= 1.0 ? 1.0
			: normalized <= 2.0 ? 2.0
			: normalized <= 5.0 ? 5.0
			: 10.0;
		return step * magnitude;
	}

	void DrawMetricGraph(
		const char* title,
		const std::vector<double>& values,
		const char* unit,
		double fixedMaximum = 0.0,
		double referenceValue = 0.0,
		const char* referenceLabel = nullptr,
		float uiScale = 1.0f
	) {
		ImGui::TextUnformatted(title);
		const ImVec2 canvasSize(ImGui::GetContentRegionAvail().x, 112.0f * uiScale);
		if (canvasSize.x <= 96.0f * uiScale) {
			return;
		}

		const ImVec2 canvasPosition = ImGui::GetCursorScreenPos();
		ImDrawList* drawList = ImGui::GetWindowDrawList();
		const float axisWidth = 66.0f * uiScale;
		const float plotLeft = canvasPosition.x + axisWidth;
		const float plotTop = canvasPosition.y + 8.0f * uiScale;
		const float plotRight = canvasPosition.x + canvasSize.x - 8.0f * uiScale;
		const float plotBottom = canvasPosition.y + canvasSize.y - 8.0f * uiScale;
		const float plotWidth = plotRight - plotLeft;
		const float plotHeight = plotBottom - plotTop;
		const double maximum = 0.0 < fixedMaximum ? fixedMaximum : FindNiceMaximum(values);

		drawList->AddRectFilled(canvasPosition, ImVec2(canvasPosition.x + canvasSize.x, canvasPosition.y + canvasSize.y),
			IM_COL32(24, 27, 32, 255));
		drawList->AddRect(canvasPosition, ImVec2(canvasPosition.x + canvasSize.x, canvasPosition.y + canvasSize.y),
			IM_COL32(70, 74, 82, 255));

		for (int tick = 0; tick <= 4; ++tick) {
			const float ratio = static_cast<float>(tick) / 4.0f;
			const float y = plotBottom - ratio * plotHeight;
			const double tickValue = maximum * static_cast<double>(ratio);
			char tickLabel[40]{};
			if (unit[0] == '%') {
				std::snprintf(tickLabel, sizeof(tickLabel), "%.0f %s", tickValue, unit);
			}
			else {
				std::snprintf(tickLabel, sizeof(tickLabel), "%.1f %s", tickValue, unit);
			}
			const ImVec2 labelSize = ImGui::CalcTextSize(tickLabel);
			drawList->AddText(ImVec2(plotLeft - labelSize.x - 6.0f * uiScale, y - labelSize.y * 0.5f),
				IM_COL32(190, 195, 205, 255), tickLabel);
			drawList->AddLine(ImVec2(plotLeft, y), ImVec2(plotRight, y), IM_COL32(63, 68, 76, 255));
		}
		drawList->AddRect(ImVec2(plotLeft, plotTop), ImVec2(plotRight, plotBottom), IM_COL32(90, 95, 105, 255));

		if (values.empty()) {
			const char* waiting = "Waiting for samples";
			drawList->AddText(ImVec2(plotLeft + 8.0f * uiScale, plotTop + 8.0f * uiScale),
				IM_COL32(150, 155, 165, 255), waiting);
		}
		else {
			drawList->PushClipRect(ImVec2(plotLeft, plotTop), ImVec2(plotRight, plotBottom), true);
			const auto pointFor = [&](size_t index) {
				const double value = (std::clamp)(values[index], 0.0, maximum);
				const float x = values.size() == 1
					? plotLeft + plotWidth
					: plotLeft + plotWidth * static_cast<float>(index) / static_cast<float>(values.size() - 1);
				const float y = plotBottom - static_cast<float>(value / maximum) * plotHeight;
				return ImVec2(x, y);
			};
			if (values.size() == 1) {
				drawList->AddCircleFilled(pointFor(0), 2.5f * uiScale, IM_COL32(100, 190, 255, 255));
			}
			else {
				for (size_t index = 1; index < values.size(); ++index) {
					drawList->AddLine(pointFor(index - 1), pointFor(index), IM_COL32(100, 190, 255, 255),
						2.0f * uiScale);
				}
			}
			drawList->PopClipRect();
		}

		if (0.0 < referenceValue and referenceLabel not_eq nullptr) {
			const float y = plotBottom - static_cast<float>(referenceValue / maximum) * plotHeight;
			const ImU32 color = IM_COL32(245, 80, 80, 255);
			drawList->AddLine(ImVec2(plotLeft, y), ImVec2(plotRight, y), color, 2.0f * uiScale);
			char label[64]{};
			std::snprintf(label, sizeof(label), "%s: %.1f %s", referenceLabel, referenceValue, unit);
			const ImVec2 labelSize = ImGui::CalcTextSize(label);
			drawList->AddText(ImVec2(plotRight - labelSize.x - 4.0f * uiScale,
				y - labelSize.y - 2.0f * uiScale), color, label);
		}

		ImGui::Dummy(canvasSize);
	}

	SceneNodeSnapshot BuildSceneSnapshot(const std::shared_ptr<Scene>& scene) {
		SceneNodeSnapshot snapshot;
		if (not scene) {
			return snapshot;
		}

		std::ostringstream name;
		name << typeid(*scene).name() << " " << std::hex
			<< reinterpret_cast<std::uintptr_t>(scene.get());
		snapshot.name = name.str();
		snapshot.ptr = scene.get();
		for (const auto& child : scene->GetChildScenes()) {
			snapshot.children.push_back(BuildSceneSnapshot(child));
		}
		return snapshot;
	}

	void DrawSceneNode(const SceneNodeSnapshot& node) {
		ImGui::PushID(node.ptr);
		if (node.children.empty()) {
			ImGui::TreeNodeEx(node.name.c_str(), ImGuiTreeNodeFlags_Leaf | ImGuiTreeNodeFlags_NoTreePushOnOpen);
		}
		else if (ImGui::TreeNode(node.name.c_str())) {
			for (const auto& child : node.children) {
				DrawSceneNode(child);
			}
			ImGui::TreePop();
		}
		ImGui::PopID();
	}
}

Debugger::Debugger() = default;

Debugger::~Debugger() {
	Shutdown();
}

bool Debugger::Initialize(SDL_Window* window, SDL_Renderer* renderer) {
	if (_ImGuiInitialized) {
		return true;
	}
	if (window == nullptr or renderer == nullptr) {
		return false;
	}

	IMGUI_CHECKVERSION();
	ImGui::CreateContext();
	ImGui::StyleColorsDark();
	baseStyle = ImGui::GetStyle();
	ImGuiSettingsHandler settingsHandler{};
	settingsHandler.TypeName = "NovotDebugger";
	settingsHandler.TypeHash = ImHashStr(settingsHandler.TypeName);
	settingsHandler.ReadOpenFn = ReadDebuggerSettingsOpen;
	settingsHandler.ReadLineFn = ReadDebuggerSettingsLine;
	settingsHandler.WriteAllFn = WriteDebuggerSettings;
	settingsHandler.UserData = &_UiScale;
	ImGui::AddSettingsHandler(&settingsHandler);
	ImGuiSettingsHandler visibilitySettingsHandler{};
	visibilitySettingsHandler.TypeName = "NovotDebuggerVisibility";
	visibilitySettingsHandler.TypeHash = ImHashStr(visibilitySettingsHandler.TypeName);
	visibilitySettingsHandler.ReadOpenFn = ReadDebuggerSettingsOpen;
	visibilitySettingsHandler.ReadLineFn = ReadDebuggerVisibilityLine;
	visibilitySettingsHandler.WriteAllFn = WriteDebuggerVisibilitySettings;
	visibilitySettingsHandler.UserData = &_Visible;
	ImGui::AddSettingsHandler(&visibilitySettingsHandler);

	if (not ImGui_ImplSDL3_InitForSDLRenderer(window, renderer)) {
		ImGui::DestroyContext();
		return false;
	}
	if (not ImGui_ImplSDLRenderer3_Init(renderer)) {
		ImGui_ImplSDL3_Shutdown();
		ImGui::DestroyContext();
		return false;
	}

	_Window = window;
	_Renderer = renderer;
	_ImGuiInitialized = true;
	return true;
}

void Debugger::Shutdown() {
	if (not _ImGuiInitialized) {
		return;
	}

	ImGui_ImplSDLRenderer3_Shutdown();
	ImGui_ImplSDL3_Shutdown();
	ImGui::DestroyContext();
	_Window = nullptr;
	_Renderer = nullptr;
	_ImGuiInitialized = false;
}

void Debugger::ProcessEvent(SDL_Event* event) {
	if (not _ImGuiInitialized or event == nullptr) {
		return;
	}
	ImGui_ImplSDL3_ProcessEvent(event);
	if (event->type == SDL_EVENT_KEY_DOWN and event->key.key == SDLK_F1 and not event->key.repeat) {
		_Visible = not _Visible;
		ImGui::MarkIniSettingsDirty();
	}
}

bool Debugger::WantsKeyboardCapture() const {
	return _ImGuiInitialized and _Visible and ImGui::GetIO().WantCaptureKeyboard;
}

bool Debugger::WantsMouseCapture() const {
	return _ImGuiInitialized and _Visible and ImGui::GetIO().WantCaptureMouse;
}

void Debugger::Draw() {
	if (not _ImGuiInitialized) {
		return;
	}

	ProcessEvents();
	ImGui::GetStyle() = baseStyle;
	ImGui::GetStyle().ScaleAllSizes(_UiScale);
	ImGui::GetStyle().FontScaleMain = _UiScale;
	ImGui_ImplSDLRenderer3_NewFrame();
	ImGui_ImplSDL3_NewFrame();
	ImGui::NewFrame();

	if (_Visible) {
		ImGui::SetNextWindowSize(ImVec2(1120.0f * _UiScale, 720.0f * _UiScale), ImGuiCond_FirstUseEver);
		const bool wasVisible = _Visible;
		if (ImGui::Begin("Novot Debugger", &_Visible)) {
			ImGui::TextDisabled("F1 toggles the debugger");
			const float previousUiScale = _UiScale;
			if (ImGui::SliderFloat("UI scale", &_UiScale, 0.75f, 2.0f, "%.2fx")) {
				const float scaleRatio = _UiScale / previousUiScale;
				const ImVec2 windowSize = ImGui::GetWindowSize();
				ImGui::SetWindowSize(ImVec2(windowSize.x * scaleRatio, windowSize.y * scaleRatio));
				ImGui::MarkIniSettingsDirty();
			}
			if (ImGui::BeginTabBar("DebuggerTabs")) {
				if (ImGui::BeginTabItem("Runtime")) {
					DrawRuntimeTab();
					ImGui::EndTabItem();
				}
				if (ImGui::BeginTabItem("Log")) {
					DrawLogTab();
					ImGui::EndTabItem();
				}
				if (ImGui::BeginTabItem("Properties")) {
					DrawPropertyTab();
					ImGui::EndTabItem();
				}
				if (ImGui::BeginTabItem("Scene Tree")) {
					DrawSceneTreeTab();
					ImGui::EndTabItem();
				}
				if (ImGui::BeginTabItem("Assets")) {
					DrawAssetsTab();
					ImGui::EndTabItem();
				}
				if (ImGui::BeginTabItem("Performance")) {
					DrawPerformanceTab();
					ImGui::EndTabItem();
				}
				ImGui::EndTabBar();
			}
		}
		ImGui::End();
		if (wasVisible not_eq _Visible) {
			ImGui::MarkIniSettingsDirty();
		}
	}

	ImGui::Render();
	ImGui_ImplSDLRenderer3_RenderDrawData(ImGui::GetDrawData(), _Renderer);
}

void Debugger::DrawRuntimeTab() {
	ImGui::Text("Debug mode: %s", PropertyManager.IsDebugMode() ? "on" : "off");
	if (ImGui::Button("Toggle Debug Mode")) {
		PushCommand({ DebuggerCommandType::ToggleDebugMode });
	}
	ImGui::SameLine();
	ImGui::Text("Collision view: %s", PropertyManager.IsCollisionDebugVisible() ? "on" : "off");
	if (ImGui::Button("Toggle Collision View")) {
		PushCommand({ DebuggerCommandType::ToggleCollisionDebugVisible });
	}

	ImGui::Separator();
	if (ImGui::Button(GameState.IsPaused() ? "Resume" : "Pause")) {
		PushCommand({ GameState.IsPaused() ? DebuggerCommandType::Resume : DebuggerCommandType::Pause });
	}
	ImGui::SameLine();
	if (ImGui::Button("Step Frame")) {
		PushCommand({ DebuggerCommandType::StepFrame });
	}

	const char* timeScaleNames[] = { "0.25x", "0.5x", "1x", "2x", "4x" };
	const float timeScaleValues[] = { 0.25f, 0.5f, 1.0f, 2.0f, 4.0f };
	static int selectedScale = 2;
	if (ImGui::Combo("Time scale", &selectedScale, timeScaleNames, IM_ARRAYSIZE(timeScaleNames))) {
		PushCommand({ DebuggerCommandType::SetTimeScale, timeScaleValues[selectedScale] });
	}

	ImGui::Separator();
	if (ImGui::Button("Stop BGM")) {
		PushCommand({ DebuggerCommandType::StopBGM });
	}
	ImGui::SameLine();
	if (ImGui::Button("Mute All")) {
		PushCommand({ DebuggerCommandType::MuteAll });
	}
	ImGui::SameLine();
	if (ImGui::Button("Unmute All")) {
		PushCommand({ DebuggerCommandType::UnmuteAll });
	}
}

void Debugger::DrawLogTab() {
	ImGui::InputText("Filter", _FilterInput, IM_ARRAYSIZE(_FilterInput));
	ImGui::SameLine();
	if (ImGui::Button("Clear")) {
		_LogLines.clear();
	}
	ImGui::Separator();
	ImGui::BeginChild("LogLines", ImVec2(0.0f, 0.0f), ImGuiChildFlags_Borders);
	const std::string filter = ToLower(_FilterInput);
	for (const auto& line : _LogLines) {
		if (not filter.empty() and ToLower(line).find(filter) == std::string::npos) {
			continue;
		}
		ImGui::TextUnformatted(line.c_str());
	}
	if (ImGui::GetScrollMaxY() <= ImGui::GetScrollY()) {
		ImGui::SetScrollHereY(1.0f);
	}
	ImGui::EndChild();
}

void Debugger::DrawPropertyTab() {
	std::vector<std::string> candidates;
	for (const auto& property : PropertyManager.GetBoundProperties()) {
		if (std::find(candidates.begin(), candidates.end(), property.name) == candidates.end()) {
			candidates.push_back(property.name);
		}
	}
	std::sort(candidates.begin(), candidates.end());
	_PropertyCandidates = std::move(candidates);

	if (ImGui::BeginTable("PropertiesTable", 2, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable)) {
		ImGui::TableSetupColumn("Property");
		ImGui::TableSetupColumn("Value");
		ImGui::TableHeadersRow();
		for (const auto& [key, value] : _Properties) {
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::TextUnformatted(key.c_str());
			ImGui::TableSetColumnIndex(1);
			ImGui::TextUnformatted(value.c_str());
		}
		ImGui::EndTable();
	}

	ImGui::Separator();
	ImGui::InputText("Name", _PropertyNameInput, IM_ARRAYSIZE(_PropertyNameInput));
	ImGui::SameLine();
	if (ImGui::Button("Choose Bound Property") and not _PropertyCandidates.empty()) {
		ImGui::OpenPopup("BoundPropertyPicker");
	}
	if (ImGui::BeginPopup("BoundPropertyPicker")) {
		for (const auto& name : _PropertyCandidates) {
			if (ImGui::Selectable(name.c_str())) {
				CopyToBuffer(_PropertyNameInput, name);
				const auto property = _Properties.find(name);
				if (property not_eq _Properties.end()) {
					CopyToBuffer(_PropertyValueInput, property->second);
				}
			}
		}
		ImGui::EndPopup();
	}
	ImGui::InputText("Value", _PropertyValueInput, IM_ARRAYSIZE(_PropertyValueInput));
	if (ImGui::Button("Apply") and _PropertyNameInput[0] not_eq '\0') {
		PushCommand({
			DebuggerCommandType::SetPropertyFromString,
			1.0f,
			_PropertyNameInput,
			_PropertyValueInput
		});
	}
}

void Debugger::DrawSceneTreeTab() {
	if (ImGui::Button("Refresh")) {
		RefreshSceneTree();
	}
	ImGui::Separator();
	if (_SceneTreeSnapshot.name.empty()) {
		ImGui::TextDisabled("No scene snapshot available");
		return;
	}
	DrawSceneNode(_SceneTreeSnapshot);
}

void Debugger::DrawAssetsTab() {
	if (_AssetSnapshots.empty()) {
		ImGui::TextDisabled("No asset snapshot available");
		return;
	}
	if (ImGui::BeginTable("AssetsTable", 2, ImGuiTableFlags_Borders | ImGuiTableFlags_RowBg | ImGuiTableFlags_Resizable)) {
		ImGui::TableSetupColumn("Asset");
		ImGui::TableSetupColumn("References");
		ImGui::TableHeadersRow();
		for (const auto& asset : _AssetSnapshots) {
			ImGui::TableNextRow();
			ImGui::TableSetColumnIndex(0);
			ImGui::TextUnformatted(asset.path.generic_string().c_str());
			ImGui::TableSetColumnIndex(1);
			ImGui::Text("%zu", asset.refCount);
		}
		ImGui::EndTable();
	}
}

void Debugger::DrawPerformanceTab() {
	const double frameSpikeThreshold = PropertyManager.GetFrameInterval();
	const double frameUpdateMaximum = FindNiceMaximum(_UpdateTimeMsHistory, frameSpikeThreshold);
	DrawMetricGraph("Frame update time", _UpdateTimeMsHistory, "ms", frameUpdateMaximum,
		frameSpikeThreshold, "Frame budget", _UiScale);
	DrawMetricGraph("Frame draw time", _DrawTimeMsHistory, "ms", 0.0, 0.0, nullptr, _UiScale);
	DrawMetricGraph("Working set", _WorkingSetHistoryMiB, "MiB", 0.0, 0.0, nullptr, _UiScale);
	DrawMetricGraph("Private memory", _PrivateUsageHistoryMiB, "MiB", 0.0, 0.0, nullptr, _UiScale);
	DrawMetricGraph("Process CPU usage", _CpuUsageHistoryPercent, "%", 100.0, 0.0, nullptr, _UiScale);
}

void Debugger::PushEvent(DebuggerEvent ev) {
	std::lock_guard<std::mutex> lock(_QueueMutex);
	_EventQueue.push_back(std::move(ev));
}

void Debugger::PushCommand(DebuggerCommand cmd) {
	std::lock_guard<std::mutex> lock(_CommandMutex);
	_CommandQueue.push_back(std::move(cmd));
}

void Debugger::ProcessEvents() {
	std::vector<DebuggerEvent> events;
	{
		std::lock_guard<std::mutex> lock(_QueueMutex);
		events.swap(_EventQueue);
	}

	for (auto& event : events) {
		switch (event.type) {
		case DebuggerEventType::WriteLine:
			_LogLines.push_back(std::move(event.text));
			if (1000 < _LogLines.size()) {
				_LogLines.erase(_LogLines.begin(), _LogLines.begin() + 250);
			}
			break;
		case DebuggerEventType::SetProperty:
			_Properties[event.key] = std::move(event.value);
			break;
		case DebuggerEventType::RecordFrameTime:
			_UpdateTimeMsHistory.push_back(event.updateMs);
			_DrawTimeMsHistory.push_back(event.drawMs);
			if (FrameTimeHistoryLimit < _UpdateTimeMsHistory.size()) {
				_UpdateTimeMsHistory.erase(_UpdateTimeMsHistory.begin());
				_DrawTimeMsHistory.erase(_DrawTimeMsHistory.begin());
			}
			break;
		case DebuggerEventType::UpdateSceneTree:
			_SceneTreeSnapshot = std::move(event.treeSnapshot);
			break;
		case DebuggerEventType::UpdateAssets:
			_AssetSnapshots = std::move(event.assetSnapshots);
			break;
		}
	}
}

void Debugger::UpdateMemoryStats() {
	const std::uint64_t now = GetTickCount64();
	if (_LastMemorySampleTick not_eq 0 and now - _LastMemorySampleTick < MemorySampleIntervalMs) {
		return;
	}
	_LastMemorySampleTick = now;

	PROCESS_MEMORY_COUNTERS_EX counters{};
	counters.cb = sizeof(counters);
	if (not GetProcessMemoryInfo(GetCurrentProcess(), reinterpret_cast<PROCESS_MEMORY_COUNTERS*>(&counters), sizeof(counters))) {
		return;
	}

	const double workingSet = static_cast<double>(counters.WorkingSetSize) / (1024.0 * 1024.0);
	const double privateUsage = static_cast<double>(counters.PrivateUsage) / (1024.0 * 1024.0);
	_WorkingSetHistoryMiB.push_back(workingSet);
	_PrivateUsageHistoryMiB.push_back(privateUsage);
	if (MemoryHistoryLimit < _WorkingSetHistoryMiB.size()) {
		_WorkingSetHistoryMiB.erase(_WorkingSetHistoryMiB.begin());
		_PrivateUsageHistoryMiB.erase(_PrivateUsageHistoryMiB.begin());
	}
}

void Debugger::UpdateCpuStats() {
	const std::uint64_t now = GetTickCount64();
	if (_LastCpuSampleTick not_eq 0 and now - _LastCpuSampleTick < CpuSampleIntervalMs) {
		return;
	}
	const bool firstSample = _LastCpuSampleTick == 0;

	FILETIME idleTime{};
	FILETIME kernelTime{};
	FILETIME userTime{};
	FILETIME creationTime{};
	FILETIME processExitTime{};
	FILETIME processKernelTime{};
	FILETIME processUserTime{};
	if (not GetSystemTimes(&idleTime, &kernelTime, &userTime) or
		not GetProcessTimes(GetCurrentProcess(), &creationTime, &processExitTime, &processKernelTime, &processUserTime)) {
		return;
	}
	_LastCpuSampleTick = now;

	const std::uint64_t systemTime = FileTimeToUInt64(kernelTime) + FileTimeToUInt64(userTime);
	const std::uint64_t processKernel = FileTimeToUInt64(processKernelTime);
	const std::uint64_t processUser = FileTimeToUInt64(processUserTime);
	if (firstSample) {
		_LastSystemTime = systemTime;
		_LastProcessKernelTime = processKernel;
		_LastProcessUserTime = processUser;
		return;
	}

	const std::uint64_t systemDelta = systemTime - _LastSystemTime;
	const std::uint64_t processDelta = processKernel - _LastProcessKernelTime + processUser - _LastProcessUserTime;
	double usage = 0.0;
	if (systemDelta not_eq 0) {
		usage = 100.0 * static_cast<double>(processDelta) / static_cast<double>(systemDelta);
	}
	_CpuUsageHistoryPercent.push_back((std::clamp)(usage, 0.0, 100.0));
	if (CpuHistoryLimit < _CpuUsageHistoryPercent.size()) {
		_CpuUsageHistoryPercent.erase(_CpuUsageHistoryPercent.begin());
	}
	_LastSystemTime = systemTime;
	_LastProcessKernelTime = processKernel;
	_LastProcessUserTime = processUser;
}

void Debugger::WriteLine(std::string msg) {
	DebuggerEvent event{};
	event.type = DebuggerEventType::WriteLine;
	event.text = std::move(msg);
	PushEvent(std::move(event));
}

void Debugger::SetProperty(std::string key, std::string value) {
	DebuggerEvent event{};
	event.type = DebuggerEventType::SetProperty;
	event.key = std::move(key);
	event.value = std::move(value);
	PushEvent(std::move(event));
}

void Debugger::Update() {
	ProcessCommands();
}

void Debugger::RecordFrameTime(double updateMs, double drawMs) {
	DebuggerEvent event{};
	event.type = DebuggerEventType::RecordFrameTime;
	event.updateMs = updateMs;
	event.drawMs = drawMs;
	PushEvent(std::move(event));
}

void Debugger::RefreshSceneTree() {
	PushCommand({ DebuggerCommandType::RequestSceneTree });
}

void Debugger::ProcessCommands() {
	std::vector<DebuggerCommand> commands;
	{
		std::lock_guard<std::mutex> lock(_CommandMutex);
		commands.swap(_CommandQueue);
	}

	for (const auto& command : commands) {
		switch (command.type) {
		case DebuggerCommandType::ToggleDebugMode:
			PropertyManager.ToggleDebugMode();
			break;
		case DebuggerCommandType::ToggleCollisionDebugVisible:
			PropertyManager.ToggleCollisionDebugVisible();
			break;
		case DebuggerCommandType::Pause:
			GameState.Pause();
			break;
		case DebuggerCommandType::Resume:
			GameState.Resume();
			break;
		case DebuggerCommandType::StepFrame:
			GameState.RequestStepFrame();
			break;
		case DebuggerCommandType::SetTimeScale:
			GameState.SetTimeScale(command.floatVal);
			break;
		case DebuggerCommandType::StopBGM:
			SoundManager.StopBGM();
			break;
		case DebuggerCommandType::MuteAll:
			SoundManager.MuteAll();
			break;
		case DebuggerCommandType::UnmuteAll:
			SoundManager.UnmuteAll();
			break;
		case DebuggerCommandType::SetPropertyFromString:
			PropertyManager.SetPropertyFromString(command.name, command.value);
			break;
		case DebuggerCommandType::RequestSceneTree: {
			DebuggerEvent event{};
			event.type = DebuggerEventType::UpdateSceneTree;
			event.treeSnapshot = BuildSceneSnapshot(SceneManager.GetCurrentScene());
			PushEvent(std::move(event));
			break;
		}
		}
	}

	for (const auto& property : PropertyManager.GetBoundProperties()) {
		SetProperty(property.name, PropertyManager.GetPropertyValueString(property.name));
	}
	UpdateMemoryStats();
	UpdateCpuStats();
	static std::uint64_t lastAssetUpdate = 0;
	const std::uint64_t now = GetTickCount64();
	if (500 <= now - lastAssetUpdate) {
		lastAssetUpdate = now;
		const auto handles = AssetManager.GetAssetHandles();
		DebuggerEvent event{};
		event.type = DebuggerEventType::UpdateAssets;
		for (const auto& [path, handle] : handles) {
			event.assetSnapshots.push_back({ path, handle.references.size() });
		}
		PushEvent(std::move(event));
	}
	ProcessEvents();
}

void Debugger::BindProperty(const std::string& key, int* target) {
	PropertyManager.BindProperty(key, target);
}

void Debugger::BindProperty(const std::string& key, float* target) {
	PropertyManager.BindProperty(key, target);
}

void Debugger::BindProperty(const std::string& key, double* target) {
	PropertyManager.BindProperty(key, target);
}

void Debugger::BindProperty(const std::string& key, bool* target) {
	PropertyManager.BindProperty(key, target);
}

void Debugger::BindProperty(const std::string& key, std::string* target) {
	PropertyManager.BindProperty(key, target);
}

void Debugger::UnbindProperty(const std::string& key) {
	PropertyManager.UnbindProperty(key);
}

void Debugger::ClearBindings() {
	PropertyManager.ClearBoundProperties();
}

#endif
