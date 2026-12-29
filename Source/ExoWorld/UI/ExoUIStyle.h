// ExoWorld UI — "ExoWorld Minimal Dark Glass" design system (palette, text, panels, vector icons, cached item icons).
// Contract file — implemented by Agent UI-FOUNDATION (UI/ExoUIStyle.cpp).
// Reference: dark graphite translucent panels, thin grey borders, soft shadows, small corner radii,
// white/light-grey typography, orange accent (#FF7300-ish). All sizes are in reference pixels (1920x1080)
// scaled by ExoUI::ScaleFor(LocalSize) so every resolution / aspect ratio keeps proportions.
#pragma once

#include "CoreMinimal.h"
#include "Layout/Geometry.h"
#include "Rendering/DrawElements.h"

class FSlateWindowElementList;
struct FSlateBrush;

namespace ExoUI
{
	// ------------------------------------------------------------------ palette
	inline const FLinearColor ColPanel       = FLinearColor(0.052f, 0.058f, 0.068f, 0.80f);
	inline const FLinearColor ColPanelSolid  = FLinearColor(0.045f, 0.050f, 0.060f, 0.94f);
	inline const FLinearColor ColPanelHi     = FLinearColor(0.105f, 0.115f, 0.135f, 0.86f);
	inline const FLinearColor ColSlot        = FLinearColor(0.090f, 0.098f, 0.114f, 0.78f);
	inline const FLinearColor ColSlotHi      = FLinearColor(0.140f, 0.150f, 0.175f, 0.92f);
	inline const FLinearColor ColBorder      = FLinearColor(1.0f, 1.0f, 1.0f, 0.10f);
	inline const FLinearColor ColBorderHi    = FLinearColor(1.0f, 1.0f, 1.0f, 0.24f);
	inline const FLinearColor ColText        = FLinearColor(0.96f, 0.96f, 0.97f, 1.0f);
	inline const FLinearColor ColTextDim     = FLinearColor(0.68f, 0.70f, 0.74f, 1.0f);
	inline const FLinearColor ColTextFaint   = FLinearColor(0.46f, 0.48f, 0.53f, 1.0f);
	inline const FLinearColor ColAccent      = FLinearColor(1.0f, 0.43f, 0.06f, 1.0f);   // orange
	inline const FLinearColor ColAccentHi    = FLinearColor(1.0f, 0.55f, 0.18f, 1.0f);
	inline const FLinearColor ColAccentSoft  = FLinearColor(1.0f, 0.43f, 0.06f, 0.20f);
	inline const FLinearColor ColAccentLine  = FLinearColor(1.0f, 0.43f, 0.06f, 0.75f);
	inline const FLinearColor ColRed         = FLinearColor(0.93f, 0.27f, 0.27f, 1.0f);
	inline const FLinearColor ColCyan        = FLinearColor(0.25f, 0.72f, 0.95f, 1.0f);
	inline const FLinearColor ColStatOrange  = FLinearColor(1.0f, 0.62f, 0.16f, 1.0f);
	inline const FLinearColor ColGreen       = FLinearColor(0.36f, 0.82f, 0.45f, 1.0f);
	inline const FLinearColor ColShadow      = FLinearColor(0.0f, 0.0f, 0.0f, 0.45f);

	/** Scale factor for a widget of LocalSize: min(W/1920, H/1080), clamped to 0.5..4.0. */
	float Scale(const FVector2D& LocalSize);

	// ------------------------------------------------------------------ shared HUD hotbar layout
	/** Number of hotbar cells (mirrors UExoInventoryComponent::NumHotbar). */
	constexpr int32 HotbarNumSlots = 8;
	/**
	 * HUD hotbar cell rectangles for a full-viewport widget of LocalSize: 8 cells, 56·S square, 6·S gap,
	 * bottom-centre with a 22·S bottom margin. Shared by SExoHud (paint + RMB) and SExoInventory (drag & drop onto the
	 * hotbar while the inventory / control panel modal is open).
	 */
	void HotbarSlotRects(const FVector2D& LocalSize, FBox2D OutRects[HotbarNumSlots]);

	// ------------------------------------------------------------------ primitives (LocalPos in widget-local pixels, already multiplied by scale)
	/** Filled / bordered rounded rectangle. Radius in pixels. */
	void DrawRounded(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Pos, const FVector2D& Size,
		float Radius, const FLinearColor& Fill, const FLinearColor& Border = FLinearColor::Transparent, float BorderWidth = 0.0f);
	/** Soft drop shadow behind a rounded rectangle (a few offset translucent rounded rects; cheap). */
	void DrawShadow(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Pos, const FVector2D& Size, float Radius, float Spread = 10.0f, float Alpha = 0.35f);
	/** Unrounded rectangle. */
	void DrawRect(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& Color);
	/** Line segment (anti-aliased thickness supported by FSlateDrawElement::MakeLines). */
	void DrawLine(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& A, const FVector2D& B, const FLinearColor& Color, float Thickness = 1.0f);
	/** Polyline (for vector icons / compass ticks / arcs). Points are local pixel positions. */
	void DrawLines(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const TArray<FVector2D>& Points, const FLinearColor& Color, float Thickness = 1.0f, bool bClosed = false);
	/** Filled circle approximation. */
	void DrawCircle(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Center, float Radius, const FLinearColor& Fill, const FLinearColor& Border = FLinearColor::Transparent, float BorderWidth = 0.0f);
	/** Vertical / horizontal gradient rectangle (two colours; Top->Bottom or Left->Right). */
	void DrawGradient(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& A, const FLinearColor& B, bool bVertical = true, float Radius = 0.0f);

	// ------------------------------------------------------------------ text (engine Roboto; supports Cyrillic)
	FVector2D MeasureText(const FString& Text, float SizePx, bool bBold = false);
	/**
	 * Draws single-line text. AlignX: 0 = left (Pos.X is the left edge), 0.5 = centered, 1 = right (Pos.X is the right edge).
	 * Pos.Y is the top of the text line. bShadow adds a subtle dark drop shadow for readability over the world.
	 */
	void DrawText(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Pos, const FString& Text, float SizePx,
		const FLinearColor& Color, bool bBold = false, float AlignX = 0.0f, bool bShadow = false);
	/** Truncates with an ellipsis to WidthPx. */
	FString Ellipsize(const FString& Text, float SizePx, bool bBold, float WidthPx);

	// ------------------------------------------------------------------ icons
	/**
	 * Single-colour minimalist line/solid icon centered at Center (Size = bounding box edge in pixels).
	 * Supported IconIds (all used by UI + item/building defs):
	 *  UI: "play", "save", "globe", "gear", "user", "exit", "bag", "craft", "build", "chat", "close", "back",
	 *      "trash", "plus", "minus", "check", "lock", "heart", "drop", "bolt", "wifi", "signal", "search",
	 *      "cube", "grid", "rotate", "snap", "hammer", "pickaxe", "axe", "compass", "dot", "chevron_right", "warning"
	 *  Items: "stone", "soil", "sand", "fiber", "log", "plank", "stick", "ingot", "ingot_copper", "nail", "frame",
	 *         "block_wood", "block_stone", "ore", "ore_iron", "ore_copper", "ore_gold", "ore_silver", "ore_uranium",
	 *         "ore_cobalt", "ore_philonite", "gem", "tool_pickaxe", "tool_axe", "tool_hammer", "tool_mallet", "misc",
	 *         Stage 5.1 drill tools "tool_drill_1".."tool_drill_4" (orange / cyan / yellow / violet accents)
	 *  Stage 5 blocks (vector glyphs): "wall_wood"/"wall_stone", "floor_*", "ceiling_*", "corner_*", "stairs_*",
	 *         "slope_*", "frame", "pipe", "container", "battery_large", "battery_small", "solar", "refiner", "assembler"
	 * Unknown ids fall back to a neutral rounded square with a dot.
	 * Stage 5 item icons rendered from the procedural atlas by DrawItemIcon: "ingot_gold", "ingot_silver",
	 *         "ingot_uranium", "ingot_cobalt", "ingot_philonite", "steel_plate", "gear", "wire", "circuit", "motor",
	 *         plus the edible food items "berries" and "mushroom", and the Stage 5.1 drill tools "tool_drill_1" (Pulse
	 *         Borer, orange), "tool_drill_2" (Wide Bore, cyan), "tool_drill_3" (Tunnel Cutter, yellow), "tool_drill_4"
	 *         (Directional Drill, violet) with distinct silhouettes (compact borer / flared wide head / twin prongs / fins + probe).
	 *  Stage 5.2 items rendered from the atlas (own palette, rows 6-7 of the 8x9 atlas; vector fallback glyphs in DrawIcon):
	 *         "comp_metal_pipe", "comp_metal_grid", "comp_copper_coil", "comp_bearing", "comp_fasteners",
	 *         "comp_servo_drive", "comp_energy_cell", "comp_composite_plate", "comp_philonite_core",
	 *         "comp_gyro_stabilizer", "comp_ion_thruster".
	 *  Stage 5.2 block icons (vector glyphs drawn on the rounded tile fallback of DrawItemIcon): "block_iron",
	 *         "frame_iron", "pipe_corner", "pipe_t", "pipe_x", "pipe_corner_t", "block_turbine",
	 *         "block_advanced_assembler", "block_base_panel".
	 *  Stage 5.4 block icon: "block_pilot_seat" (pilot chair with backrest, headrest, armrest, pedestal and joystick).
	 *  Stage 5.8: "block_hydro" (hydro generator: housing arch + generator house + runner + water waves), "block_lamp", "block_spotlight".
	 *  Stage 5.6 vehicle part icons: "block_wheel_1x1", "block_wheel_3x3", "block_wheel_5x5" (tire + rim + spokes, growing
	 *         size/tread detail), "block_track_1x5", "block_track_2x9", "block_track_3x16" (caterpillar belt loop with
	 *         road wheels, growing roller count/height) and the UI tab glyph "vehicle" (wheel + motion lines).
	 */
	void DrawIcon(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Center, float Size, FName IconId, const FLinearColor& Color, float Thickness = 1.6f);
	/** Coloured "item" icon (procedural cached texture or layered primitives). Tint recolours the base colour. */
	void DrawItemIcon(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Center, float Size, FName IconId, const FLinearColor& Tint, float Alpha = 1.0f);

	// ------------------------------------------------------------------ accent colours for character profile presets
	FLinearColor AccentForIndex(uint8 Index);
	const TCHAR* AccentName(uint8 Index);
	int32 NumAccents();
}
