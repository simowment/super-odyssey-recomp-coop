#pragma once
#include <stdbool.h>

// Install the ImGui::Render() hook so our Co-op HUD & F2 menu render natively inside Vulkan.
bool ui_imgui_init(void);
void ui_imgui_toggle_menu(void);
bool ui_imgui_is_menu_open(void);
