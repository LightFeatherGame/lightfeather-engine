#include "lightfeather_engine.h"

namespace {

class QuitImmediately final : public lightfeather::IGame {
public:
    void Initialize(lightfeather::Engine& engine) override {
        m_window = engine.Window();
    }

    void OnResize(int, int) override {}
    void Update(float, lightfeather::Input&) override {}
    void Render(lightfeather::Renderer&) override {}
    bool WantsQuit() const override { return true; }

    HWND Window() const { return m_window; }

private:
    HWND m_window = nullptr;
};

} // namespace

int main() {
    lightfeather::EngineConfig config;
    config.windowTitle = L"LightFeather lifecycle test";
    config.windowClass = L"LightFeatherEngineLifecycleTestWindow";

    lightfeather::Engine engine(config);
    for (int run = 0; run < 2; ++run) {
        QuitImmediately game;
        if (engine.Run(game) != 0) return 1;
        if (!game.Window() || IsWindow(game.Window())) return 2;
        if (engine.Window() != nullptr) return 3;
    }

    return 0;
}
