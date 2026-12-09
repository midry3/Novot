#pragma once

#if defined(_DEBUG) and not defined(_NOVOT_NO_DEBUGGER)
#include <Singleton.h>
#include <cstdint>
#include <filesystem>
#include <map>
#include <mutex>
#include <string>
#include <vector>
#include <format>

struct SDL_Window;
struct SDL_Renderer;
union SDL_Event;

namespace fs = std::filesystem;

struct SceneNodeSnapshot {
	std::string name;
	void* ptr = nullptr;
	std::vector<SceneNodeSnapshot> children;
};

struct AssetSnapshot {
	fs::path path;
	size_t refCount = 0;
};

enum class DebuggerEventType {
	WriteLine,
	SetProperty,
	RecordFrameTime,
	UpdateSceneTree,
	UpdateAssets
};

struct DebuggerEvent {
	DebuggerEventType type;
	std::string text;
	std::string key;
	std::string value;
	double updateMs = 0.0;
	double drawMs = 0.0;
	SceneNodeSnapshot treeSnapshot;
	std::vector<AssetSnapshot> assetSnapshots;
};

enum class DebuggerCommandType {
	ToggleDebugMode,
	ToggleCollisionDebugVisible,
	Pause,
	Resume,
	StepFrame,
	SetTimeScale,
	StopBGM,
	MuteAll,
	UnmuteAll,
	SetPropertyFromString,
	RequestSceneTree
};

struct DebuggerCommand {
	DebuggerCommandType type;
	float floatVal = 1.0f;
	std::string name;
	std::string value;
};

class Debugger : public Singleton<Debugger> {
private:
	std::mutex _QueueMutex;
	std::vector<DebuggerEvent> _EventQueue;
	std::mutex _CommandMutex;
	std::vector<DebuggerCommand> _CommandQueue;

	bool _ImGuiInitialized = false;
	bool _Visible = true;
	float _UiScale = 1.0f;
	SDL_Window* _Window = nullptr;
	SDL_Renderer* _Renderer = nullptr;

	std::map<std::string, std::string> _Properties;
	std::vector<std::string> _LogLines;
	char _FilterInput[256]{};
	char _PropertyNameInput[128]{};
	char _PropertyValueInput[256]{};
	std::vector<std::string> _PropertyCandidates;
	SceneNodeSnapshot _SceneTreeSnapshot;
	std::vector<AssetSnapshot> _AssetSnapshots;

	std::vector<double> _WorkingSetHistoryMiB;
	std::vector<double> _PrivateUsageHistoryMiB;
	std::vector<double> _UpdateTimeMsHistory;
	std::vector<double> _DrawTimeMsHistory;
	std::vector<double> _CpuUsageHistoryPercent;
	std::uint64_t _LastMemorySampleTick = 0;
	std::uint64_t _LastProcessKernelTime = 0;
	std::uint64_t _LastProcessUserTime = 0;
	std::uint64_t _LastSystemTime = 0;
	std::uint64_t _LastCpuSampleTick = 0;

	static constexpr std::uint64_t MemorySampleIntervalMs = 250;
	static constexpr std::uint64_t CpuSampleIntervalMs = 250;
	static constexpr size_t MemoryHistoryLimit = 240;
	static constexpr size_t FrameTimeHistoryLimit = 240;
	static constexpr size_t CpuHistoryLimit = 240;

	void PushEvent(DebuggerEvent ev);
	void PushCommand(DebuggerCommand cmd);
	void ProcessEvents();
	void DrawRuntimeTab();
	void DrawLogTab();
	void DrawPropertyTab();
	void DrawSceneTreeTab();
	void DrawAssetsTab();
	void DrawPerformanceTab();
	void UpdateMemoryStats();
	void UpdateCpuStats();

public:
	friend class Singleton<Debugger>;
	bool Initialize(SDL_Window* window, SDL_Renderer* renderer);
	void Shutdown();
	void ProcessEvent(SDL_Event* event);
	void Draw();
	bool WantsKeyboardCapture() const;
	bool WantsMouseCapture() const;

	void WriteLine(std::string msg);
	void SetProperty(std::string key, std::string value);
	void Update();
	~Debugger();

	void RecordFrameTime(double updateMs, double drawMs);
	void RefreshSceneTree();
	void ProcessCommands();

	void BindProperty(const std::string& key, int* target);
	void BindProperty(const std::string& key, float* target);
	void BindProperty(const std::string& key, double* target);
	void BindProperty(const std::string& key, bool* target);
	void BindProperty(const std::string& key, std::string* target);
	void UnbindProperty(const std::string& key);
	void ClearBindings();

protected:
	Debugger();
};

#define DebuggerWriteLine(msg) Debugger::GetInstance().WriteLine(msg)
#define DebuggerWriteLineFmt(msg, ...) Debugger::GetInstance().WriteLine(std::format(msg, ##__VA_ARGS__))

#define DebuggerSetProperty(key, value) Debugger::GetInstance().SetProperty(key, value)
#define DebuggerUpdate() Debugger::GetInstance().Update()
#define DebuggerBindProperty(key, target) Debugger::GetInstance().BindProperty(key, target)
#define DebuggerRecordFrameTime(updateMs, drawMs) Debugger::GetInstance().RecordFrameTime(updateMs, drawMs)
#define DebuggerUnbindProperty(key) Debugger::GetInstance().UnbindProperty(key)
#define DebuggerRefreshSceneTree() Debugger::GetInstance().RefreshSceneTree()
#define DebuggerProcessCommands() Debugger::GetInstance().ProcessCommands()
#else
#define DebuggerWriteLine(msg)
#define DebuggerSetProperty(key, value)
#define DebuggerUpdate()
#define DebuggerBindProperty(key, target)
#define DebuggerRecordFrameTime(updateMs, drawMs)
#define DebuggerUnbindProperty(key)
#define DebuggerRefreshSceneTree()
#define DebuggerProcessCommands()
#endif
