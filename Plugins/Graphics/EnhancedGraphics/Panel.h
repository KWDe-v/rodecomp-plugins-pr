// The in-game settings panel: /graphics in the chat opens or closes a window with every setting of the plugin.
// A change applies at once and is saved to plugins\EnhancedGraphics.toml.
#ifndef RAGEXE_PLUGIN_ENHANCEDGRAPHICS_PANEL_H
#define RAGEXE_PLUGIN_ENHANCEDGRAPHICS_PANEL_H

struct RoHostApi;

namespace enhanced {
  // CSession::GetTalkType (hooked): recognises /graphics.
  bool InstallPanel(const RoHostApi* host);
}

#endif
