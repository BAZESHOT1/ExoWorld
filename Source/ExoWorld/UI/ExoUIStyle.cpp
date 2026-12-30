// ExoWorld UI — "ExoWorld Minimal Dark Glass" design system implementation.
// Palette lives in ExoUIStyle.h. Everything here is immediate-mode Slate drawing: cached rounded-box brushes,
// colour/gradient primitives, Roboto text helpers, single-colour vector icons and a procedurally generated
// item icon atlas (software-rasterised SDF shapes, built once into a transient UTexture2D).
#include "UI/ExoUIStyle.h"

#include "UI/ExoLocalization.h"

#include "Brushes/SlateColorBrush.h"
#include "Brushes/SlateRoundedBoxBrush.h"
#include "Engine/Texture2D.h"
#include "Fonts/FontMeasure.h"
#include "Framework/Application/SlateApplication.h"
#include "Rendering/SlateRenderer.h"
#include "Styling/CoreStyle.h"
#include "UObject/StrongObjectPtr.h"

#include <initializer_list>

namespace
{
	FORCEINLINE FVector2f ToV2(const FVector2D& V)
	{
		return FVector2f(static_cast<float>(V.X), static_cast<float>(V.Y));
	}

	FORCEINLINE FVector2f ToV2(float X, float Y)
	{
		return FVector2f(X, Y);
	}

	FORCEINLINE FPaintGeometry MakeGeom(const FGeometry& Geo, const FVector2D& Pos, const FVector2D& Size)
	{
		return Geo.ToPaintGeometry(ToV2(Size), FSlateLayoutTransform(ToV2(Pos)));
	}

	FORCEINLINE FPaintGeometry MakeGeom(const FGeometry& Geo, float X, float Y, float W, float H)
	{
		return Geo.ToPaintGeometry(FVector2f(W, H), FSlateLayoutTransform(FVector2f(X, Y)));
	}

	FSlateColorBrush* GetWhiteBrush()
	{
		static FSlateColorBrush* Brush = new FSlateColorBrush(FLinearColor::White);
		return Brush;
	}

	// ------------------------------------------------------------------ rounded-box brush cache
	struct FRoundedKey
	{
		uint32 Fill = 0;
		uint32 Outline = 0;
		uint32 RadiusQ = 0; // 1/8 px
		uint32 WidthQ = 0;  // 1/16 px

		bool operator==(const FRoundedKey& O) const
		{
			return Fill == O.Fill && Outline == O.Outline && RadiusQ == O.RadiusQ && WidthQ == O.WidthQ;
		}
	};

	FORCEINLINE uint32 GetTypeHash(const FRoundedKey& K)
	{
		return HashCombine(HashCombine(K.Fill, K.Outline), HashCombine(K.RadiusQ, K.WidthQ));
	}

	FORCEINLINE uint32 PackColor(const FLinearColor& C)
	{
		const FColor Q = C.ToFColor(true);
		return (static_cast<uint32>(Q.R) << 24) | (static_cast<uint32>(Q.G) << 16) | (static_cast<uint32>(Q.B) << 8) | static_cast<uint32>(Q.A);
	}

	// NOTE: Slate's MakeBox uses the element tint as the rounded-box fill colour; the brush only carries the
	// corner radii and the outline settings. The cache key therefore covers radius + outline + outline width.
	FSlateRoundedBoxBrush* MakeRoundedBrush(float Radius, const FLinearColor& Outline, float Width)
	{
		// Heap-allocated and never destroyed at exit: Slate may already be shut down when static destructors run.
		static TMap<FRoundedKey, FSlateRoundedBoxBrush*>* Cache = new TMap<FRoundedKey, FSlateRoundedBoxBrush*>();

		FRoundedKey Key;
		Key.Outline = PackColor(Outline);
		Key.RadiusQ = static_cast<uint32>(FMath::Clamp(FMath::RoundToInt(Radius * 8.0f), 0, 1 << 20));
		Key.WidthQ = static_cast<uint32>(FMath::Clamp(FMath::RoundToInt(Width * 16.0f), 0, 1 << 16));

		if (FSlateRoundedBoxBrush** Found = Cache->Find(Key))
		{
			return *Found;
		}

		// Keep the cache bounded when callers animate colours: old brushes are never referenced after the
		// frame that drew them, so clearing is safe.
		if (Cache->Num() > 4096)
		{
			for (auto& Pair : *Cache)
			{
				delete Pair.Value;
			}
			Cache->Reset();
		}

		const FVector4 Radii(Radius, Radius, Radius, Radius);
		FSlateRoundedBoxBrush* Brush = nullptr;
		if (Width > 0.0f && Outline.A > 0.001f)
		{
			Brush = new FSlateRoundedBoxBrush(FLinearColor::White, Radii, FSlateColor(Outline), Width);
		}
		else
		{
			Brush = new FSlateRoundedBoxBrush(FLinearColor::White, Radii);
		}
		Cache->Add(Key, Brush);
		return Brush;
	}

	FSlateFontInfo MakeFont(float SizePx, bool bBold)
	{
		// Slate font sizes are points at 96 DPI (px = pt * 4/3); expose "pixel em size" through the API.
		const float PointSize = FMath::Clamp(SizePx * 0.75f, 4.0f, 400.0f);
		return FCoreStyle::GetDefaultFontStyle(bBold ? FName(TEXT("Bold")) : FName(TEXT("Regular")), PointSize);
	}
}

// ============================================================================ ExoUI namespace
namespace ExoUI
{
	float Scale(const FVector2D& LocalSize)
	{
		const float S = FMath::Min(static_cast<float>(LocalSize.X) / 1920.0f, static_cast<float>(LocalSize.Y) / 1080.0f);
		return FMath::Clamp(S, 0.5f, 4.0f);
	}

	// ------------------------------------------------------------------ primitives
	void HotbarSlotRects(const FVector2D& LocalSize, FBox2D OutRects[HotbarNumSlots])
	{
		const float S = FMath::Max(0.1f, Scale(LocalSize));
		const float Cell = 56.0f * S;
		const float Gap = 6.0f * S;
		const float TotalW = (float)HotbarNumSlots * Cell + (float)(HotbarNumSlots - 1) * Gap;
		const float X0 = ((float)LocalSize.X - TotalW) * 0.5f;
		const float Y0 = (float)LocalSize.Y - 22.0f * S - Cell;
		for (int32 i = 0; i < HotbarNumSlots; ++i)
		{
			const float X = X0 + (float)i * (Cell + Gap);
			OutRects[i] = FBox2D(FVector2D(X, Y0), FVector2D(X + Cell, Y0 + Cell));
		}
	}

	void DrawRect(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Pos, const FVector2D& Size, const FLinearColor& Color)
	{
		if (Size.X <= 0.0 || Size.Y <= 0.0 || Color.A <= 0.001f)
		{
			return;
		}
		FSlateDrawElement::MakeBox(Out, Layer, MakeGeom(Geo, Pos, Size), GetWhiteBrush(), ESlateDrawEffect::None, Color);
	}

	void DrawRounded(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Pos, const FVector2D& Size, float Radius,
		const FLinearColor& Fill, const FLinearColor& Border, float BorderWidth)
	{
		if (Size.X <= 0.0 || Size.Y <= 0.0)
		{
			return;
		}
		const bool bHasFill = Fill.A > 0.001f;
		const bool bHasBorder = Border.A > 0.001f && BorderWidth > 0.0f;
		if (!bHasFill && !bHasBorder)
		{
			return;
		}
		const float MaxR = static_cast<float>(FMath::Min(Size.X, Size.Y)) * 0.5f;
		const float R = FMath::Clamp(Radius, 0.0f, MaxR);
		if (R < 0.05f)
		{
			if (bHasFill)
			{
				DrawRect(Out, Layer, Geo, Pos, Size, Fill);
			}
			if (bHasBorder)
			{
				const float BW = FMath::Max(1.0f, BorderWidth);
				DrawRect(Out, Layer, Geo, Pos, FVector2D(Size.X, BW), Border);
				DrawRect(Out, Layer, Geo, FVector2D(Pos.X, Pos.Y + Size.Y - BW), FVector2D(Size.X, BW), Border);
				DrawRect(Out, Layer, Geo, FVector2D(Pos.X, Pos.Y + BW), FVector2D(BW, FMath::Max(0.0, Size.Y - 2.0 * BW)), Border);
				DrawRect(Out, Layer, Geo, FVector2D(Pos.X + Size.X - BW, Pos.Y + BW), FVector2D(BW, FMath::Max(0.0, Size.Y - 2.0 * BW)), Border);
			}
			return;
		}
		const FSlateRoundedBoxBrush* Brush = MakeRoundedBrush(R, Border, bHasBorder ? FMath::Max(1.0f, BorderWidth) : 0.0f);
		// Fill goes through the element tint; outline comes from the brush's outline settings.
		FSlateDrawElement::MakeBox(Out, Layer, MakeGeom(Geo, Pos, Size), Brush, ESlateDrawEffect::None, bHasFill ? Fill : FLinearColor::Transparent);
	}

	void DrawShadow(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Pos, const FVector2D& Size, float Radius, float Spread, float Alpha)
	{
		if (Size.X <= 0.0 || Size.Y <= 0.0 || Alpha <= 0.001f || Spread <= 0.0f)
		{
			return;
		}
		// Three stacked translucent rounded rects expanding outwards (cheap, soft enough behind glass panels).
		static const float Expand[3] = { 1.0f, 0.58f, 0.24f };
		static const float Weight[3] = { 0.22f, 0.34f, 0.55f };
		for (int32 i = 0; i < 3; ++i)
		{
			const float E = Spread * Expand[i];
			const float A = FMath::Clamp(Alpha * Weight[i], 0.0f, 1.0f);
			const float OffY = Spread * 0.30f * (1.0f - Expand[i] * 0.5f);
			DrawRounded(Out, Layer, Geo,
				FVector2D(Pos.X - E, Pos.Y - E + OffY),
				FVector2D(Size.X + 2.0f * E, Size.Y + 2.0f * E),
				Radius + E, FLinearColor(0.0f, 0.0f, 0.0f, A));
		}
	}

	void DrawGradient(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Pos, const FVector2D& Size,
		const FLinearColor& A, const FLinearColor& B, bool bVertical, float Radius)
	{
		if (Size.X <= 0.0 || Size.Y <= 0.0)
		{
			return;
		}
		TArray<FSlateGradientStop> Stops;
		Stops.Reserve(2);
		if (bVertical)
		{
			// Orient_Horizontal = stops interpreted along Y (top -> bottom).
			Stops.Emplace(FVector2f(0.0f, 0.0f), A);
			Stops.Emplace(FVector2f(0.0f, static_cast<float>(Size.Y)), B);
		}
		else
		{
			// Orient_Vertical = stops interpreted along X (left -> right).
			Stops.Emplace(FVector2f(0.0f, 0.0f), A);
			Stops.Emplace(FVector2f(static_cast<float>(Size.X), 0.0f), B);
		}
		const float R = FMath::Max(0.0f, Radius);
		FSlateDrawElement::MakeGradient(Out, Layer, MakeGeom(Geo, Pos, Size), MoveTemp(Stops),
			bVertical ? Orient_Horizontal : Orient_Vertical, ESlateDrawEffect::None, FVector4f(R, R, R, R));
	}

	void DrawLines(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const TArray<FVector2D>& Points, const FLinearColor& Color, float Thickness, bool bClosed)
	{
		if (Points.Num() < 2 || Color.A <= 0.001f)
		{
			return;
		}
		TArray<FVector2f> Pts;
		Pts.Reserve(Points.Num() + (bClosed ? 1 : 0));
		for (const FVector2D& P : Points)
		{
			Pts.Add(FVector2f(static_cast<float>(P.X), static_cast<float>(P.Y)));
		}
		if (bClosed)
		{
			const FVector2f First = Pts[0];
			Pts.Add(First);
		}
		FSlateDrawElement::MakeLines(Out, Layer, Geo.ToPaintGeometry(), MoveTemp(Pts), ESlateDrawEffect::None, Color, true, FMath::Max(0.5f, Thickness));
	}

	void DrawLine(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& A, const FVector2D& B, const FLinearColor& Color, float Thickness)
	{
		if (Color.A <= 0.001f)
		{
			return;
		}
		TArray<FVector2f> Pts;
		Pts.Reserve(2);
		Pts.Add(ToV2(A));
		Pts.Add(ToV2(B));
		FSlateDrawElement::MakeLines(Out, Layer, Geo.ToPaintGeometry(), MoveTemp(Pts), ESlateDrawEffect::None, Color, true, FMath::Max(0.5f, Thickness));
	}

	void DrawCircle(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Center, float Radius, const FLinearColor& Fill, const FLinearColor& Border, float BorderWidth)
	{
		if (Radius <= 0.05f)
		{
			return;
		}
		DrawRounded(Out, Layer, Geo, FVector2D(Center.X - Radius, Center.Y - Radius), FVector2D(Radius * 2.0f, Radius * 2.0f), Radius, Fill, Border, BorderWidth);
	}

	// ------------------------------------------------------------------ text
	FVector2D MeasureText(const FString& Text, float SizePx, bool bBold)
	{
		if (Text.IsEmpty() || SizePx <= 0.0f)
		{
			return FVector2D(0.0f, 0.0f);
		}
		if (FSlateApplication::IsInitialized())
		{
			if (FSlateRenderer* Renderer = FSlateApplication::Get().GetRenderer())
			{
				const TSharedRef<FSlateFontMeasure> Measure = Renderer->GetFontMeasureService();
				const FVector2f M = Measure->Measure(FStringView(Text), MakeFont(SizePx, bBold));
				return FVector2D(static_cast<double>(M.X), static_cast<double>(M.Y));
			}
		}
		return FVector2D(static_cast<double>(Text.Len()) * SizePx * 0.55, SizePx * 1.2f);
	}

	void DrawText(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Pos, const FString& Text, float SizePx,
		const FLinearColor& Color, bool bBold, float AlignX, bool bShadow)
	{
		if (Text.IsEmpty() || Color.A <= 0.001f)
		{
			return;
		}
		const FSlateFontInfo Font = MakeFont(SizePx, bBold);
		double X = Pos.X;
		if (AlignX != 0.0f)
		{
			const FVector2D M = MeasureText(Text, SizePx, bBold);
			X -= M.X * static_cast<double>(AlignX);
		}
		const FVector2D M = MeasureText(Text, SizePx, bBold);
		if (bShadow)
		{
			const float Off = FMath::Max(1.0f, SizePx * 0.055f);
			const FLinearColor ShadowCol(0.0f, 0.0f, 0.0f, 0.62f * Color.A);
			FSlateDrawElement::MakeText(Out, Layer, MakeGeom(Geo, static_cast<float>(X) + Off * 0.5f, static_cast<float>(Pos.Y) + Off, static_cast<float>(M.X) + 4.0f, static_cast<float>(M.Y) + 4.0f), Text, Font, ESlateDrawEffect::None, ShadowCol);
		}
		FSlateDrawElement::MakeText(Out, Layer, MakeGeom(Geo, static_cast<float>(X), static_cast<float>(Pos.Y), static_cast<float>(M.X) + 4.0f, static_cast<float>(M.Y) + 4.0f), Text, Font, ESlateDrawEffect::None, Color);
	}

	FString Ellipsize(const FString& Text, float SizePx, bool bBold, float WidthPx)
	{
		if (Text.IsEmpty())
		{
			return Text;
		}
		if (MeasureText(Text, SizePx, bBold).X <= WidthPx)
		{
			return Text;
		}
		const FString Ell = TEXT("…");
		const float EllW = static_cast<float>(MeasureText(Ell, SizePx, bBold).X);
		if (WidthPx <= EllW)
		{
			return Ell;
		}
		int32 Lo = 0;
		int32 Hi = Text.Len();
		while (Lo < Hi)
		{
			const int32 Mid = (Lo + Hi + 1) / 2;
			if (MeasureText(Text.Left(Mid), SizePx, bBold).X + EllW <= WidthPx)
			{
				Lo = Mid;
			}
			else
			{
				Hi = Mid - 1;
			}
		}
		return Text.Left(FMath::Max(0, Lo)).TrimEnd() + Ell;
	}

	// ------------------------------------------------------------------ vector icons
	namespace
	{
		/** Tiny drawing pen in a normalised [-1, 1] icon box, mapped to pixel coordinates around (CX, CY). */
		struct FIconPen
		{
			FSlateWindowElementList& Out;
			int32 Layer;
			const FGeometry& Geo;
			float CX;
			float CY;
			float H;
			float T;
			FLinearColor Col;

			FVector2D P(float x, float y) const { return FVector2D(CX + x * H, CY + y * H); }
			float Stroke(float Mul = 1.0f) const { return FMath::Max(1.0f, T * Mul); }

			void L(float x0, float y0, float x1, float y1, float Mul = 1.0f) const
			{
				ExoUI::DrawLine(Out, Layer, Geo, P(x0, y0), P(x1, y1), Col, Stroke(Mul));
			}

			void Poly(std::initializer_list<FVector2D> Pts, bool bClosed = false, float Mul = 1.0f) const
			{
				TArray<FVector2D> Arr;
				Arr.Reserve(static_cast<int32>(Pts.size()) + 1);
				for (const FVector2D& Pn : Pts)
				{
					Arr.Add(P(static_cast<float>(Pn.X), static_cast<float>(Pn.Y)));
				}
				if (bClosed && Arr.Num() > 0)
				{
					const FVector2D First = Arr[0];
					Arr.Add(First);
				}
				ExoUI::DrawLines(Out, Layer, Geo, Arr, Col, Stroke(Mul), false);
			}

			void Arc(float cx, float cy, float rx, float ry, float A0Deg, float A1Deg, int32 Segs = 24, float Mul = 1.0f) const
			{
				TArray<FVector2D> Arr;
				Arr.Reserve(Segs + 1);
				for (int32 i = 0; i <= Segs; ++i)
				{
					const float A = FMath::DegreesToRadians(A0Deg + (A1Deg - A0Deg) * static_cast<float>(i) / static_cast<float>(Segs));
					Arr.Add(P(cx + FMath::Cos(A) * rx, cy + FMath::Sin(A) * ry));
				}
				ExoUI::DrawLines(Out, Layer, Geo, Arr, Col, Stroke(Mul), false);
			}

			void Circ(float cx, float cy, float r, bool bFilled) const
			{
				if (bFilled)
				{
					ExoUI::DrawCircle(Out, Layer, Geo, P(cx, cy), r * H, Col);
				}
				else
				{
					Arc(cx, cy, r, r, 0.0f, 360.0f, 30);
				}
			}

			void FillRect(float x0, float y0, float x1, float y1) const
			{
				const FVector2D A = P(x0, y0);
				const FVector2D B = P(x1, y1);
				ExoUI::DrawRect(Out, Layer, Geo, A, FVector2D(B.X - A.X, B.Y - A.Y), Col);
			}

			void StrokeRect(float x0, float y0, float x1, float y1, float R = 0.0f) const
			{
				const FVector2D A = P(x0, y0);
				const FVector2D B = P(x1, y1);
				ExoUI::DrawRounded(Out, Layer, Geo, A, FVector2D(B.X - A.X, B.Y - A.Y), FMath::Max(0.0f, R * H), FLinearColor::Transparent, Col, Stroke());
			}

			void FillRound(float x0, float y0, float x1, float y1, float R) const
			{
				const FVector2D A = P(x0, y0);
				const FVector2D B = P(x1, y1);
				ExoUI::DrawRounded(Out, Layer, Geo, A, FVector2D(B.X - A.X, B.Y - A.Y), FMath::Max(0.0f, R * H), Col);
			}

			/** Filled polygon via horizontal scanlines (thick anti-aliased line segments). */
			void ScanFill(const TArray<FVector2D>& Poly, float ThickMul = 1.2f) const
			{
				if (Poly.Num() < 3)
				{
					return;
				}
				float MinY = static_cast<float>(Poly[0].Y);
				float MaxY = MinY;
				for (const FVector2D& V : Poly)
				{
					MinY = FMath::Min(MinY, static_cast<float>(V.Y));
					MaxY = FMath::Max(MaxY, static_cast<float>(V.Y));
				}
				const float PixMinY = CY + MinY * H;
				const float PixMaxY = CY + MaxY * H;
				const float Step = FMath::Max(1.5f, T * 0.85f);
				const int32 Rows = FMath::Clamp(FMath::CeilToInt((PixMaxY - PixMinY) / Step), 1, 96);
				for (int32 r = 0; r < Rows; ++r)
				{
					const float Sy = MinY + (MaxY - MinY) * (static_cast<float>(r) + 0.5f) / static_cast<float>(Rows);
					float Xs[16];
					int32 N = 0;
					for (int32 i = 0; i < Poly.Num() && N < 16; ++i)
					{
						const FVector2D& A = Poly[i];
						const FVector2D& B = Poly[(i + 1) % Poly.Num()];
						if ((A.Y <= Sy && B.Y > Sy) || (B.Y <= Sy && A.Y > Sy))
						{
							Xs[N++] = static_cast<float>(A.X + (Sy - A.Y) / (B.Y - A.Y) * (B.X - A.X));
						}
					}
					for (int32 i = 0; i < N; ++i)
					{
						for (int32 j = i + 1; j < N; ++j)
						{
							if (Xs[j] < Xs[i])
							{
								const float Tmp = Xs[i];
								Xs[i] = Xs[j];
								Xs[j] = Tmp;
							}
						}
					}
					for (int32 i = 0; i + 1 < N; i += 2)
					{
						ExoUI::DrawLine(Out, Layer, Geo, P(Xs[i], Sy), P(Xs[i + 1], Sy), Col, Step * ThickMul);
					}
				}
			}

			void ScanFill(std::initializer_list<FVector2D> Pts, float ThickMul = 1.2f) const
			{
				TArray<FVector2D> Arr(Pts);
				ScanFill(Arr, ThickMul);
			}
		};

		void DrawPickaxeGlyph(const FIconPen& P)
		{
			P.L(-0.72f, 0.72f, 0.46f, -0.46f, 1.05f);
			P.Arc(0.46f, -0.46f, 0.74f, 0.74f, 92.0f, 196.0f, 16, 1.1f);
		}

		void DrawAxeGlyph(const FIconPen& P)
		{
			P.L(-0.72f, 0.72f, 0.34f, -0.34f, 1.05f);
			P.ScanFill({ FVector2D(0.10f, -0.80f), FVector2D(0.58f, -0.62f), FVector2D(0.88f, -0.16f), FVector2D(0.62f, 0.10f), FVector2D(0.30f, -0.22f), FVector2D(0.06f, -0.50f) });
		}

		void DrawHammerGlyph(const FIconPen& P, bool bRoundHead)
		{
			P.L(-0.66f, 0.74f, 0.30f, -0.22f, 1.05f);
			if (bRoundHead)
			{
				P.FillRound(0.02f, -0.78f, 0.92f, -0.10f, 0.22f);
			}
			else
			{
				P.Poly({ FVector2D(-0.06f, -0.74f), FVector2D(0.72f, -0.14f), FVector2D(0.84f, 0.04f), FVector2D(0.62f, 0.24f), FVector2D(-0.26f, -0.46f) }, true);
				P.ScanFill({ FVector2D(-0.02f, -0.72f), FVector2D(0.70f, -0.14f), FVector2D(0.84f, 0.06f), FVector2D(0.62f, 0.24f), FVector2D(-0.24f, -0.44f) });
			}
		}

		/** Stage 5.1 drill tool glyph (monochrome line-art fallback for "tool_drill_1..4"): drill body, grip, bit. */
		void DrawDrillGlyph(const FIconPen& P, int32 Tier)
		{
			// Rear grip + pistol body pointing right.
			P.L(-0.34f, 0.18f, -0.52f, 0.82f, 1.1f);
			P.Poly({ FVector2D(-0.78f, -0.18f), FVector2D(0.06f, -0.28f), FVector2D(0.12f, 0.16f), FVector2D(-0.66f, 0.24f) }, true);
			P.L(-0.56f, -0.04f, 0.0f, -0.10f, 0.8f);
			if (Tier == 1)
			{
				// Wide bore: flared cutter head.
				P.Poly({ FVector2D(0.12f, -0.18f), FVector2D(0.42f, -0.46f), FVector2D(0.42f, 0.42f), FVector2D(0.12f, 0.14f) }, true);
				P.L(0.80f, -0.52f, 0.80f, 0.48f, 1.25f);
				P.L(0.42f, -0.02f, 0.80f, -0.02f, 0.8f);
			}
			else if (Tier == 2)
			{
				// Tunnel cutter: top handle + twin prongs around the centre tooth.
				P.Poly({ FVector2D(-0.62f, -0.20f), FVector2D(-0.62f, -0.64f), FVector2D(-0.06f, -0.64f), FVector2D(-0.06f, -0.30f) });
				P.L(-0.06f, -0.04f, 0.34f, -0.04f, 0.9f);
				P.Poly({ FVector2D(0.84f, -0.10f), FVector2D(0.16f, -0.36f), FVector2D(0.16f, 0.08f) });
				P.Poly({ FVector2D(0.84f, 0.22f), FVector2D(0.16f, 0.36f), FVector2D(0.16f, 0.10f) });
			}
			else if (Tier >= 3)
			{
				// Directional drill: rear fins + long probe.
				P.Poly({ FVector2D(-0.78f, -0.18f), FVector2D(-0.94f, -0.50f), FVector2D(-0.62f, -0.24f) });
				P.Poly({ FVector2D(-0.72f, 0.24f), FVector2D(-0.92f, 0.62f), FVector2D(-0.60f, 0.26f) });
				P.L(0.12f, -0.02f, 0.92f, -0.02f, 1.3f);
				P.Poly({ FVector2D(0.58f, -0.30f), FVector2D(0.92f, -0.02f), FVector2D(0.58f, 0.26f) });
			}
			else
			{
				// Pulse borer: compact tapered bit.
				P.Poly({ FVector2D(0.12f, -0.14f), FVector2D(0.88f, -0.02f), FVector2D(0.12f, 0.12f) }, true);
			}
		}

		void DrawOreGlyph(const FIconPen& P, int32 Dots, float DotR, float Spread)
		{
			// Rock outline.
			P.Poly({ FVector2D(-0.72f, 0.30f), FVector2D(-0.52f, -0.28f), FVector2D(-0.08f, -0.58f), FVector2D(0.42f, -0.48f), FVector2D(0.76f, -0.02f), FVector2D(0.70f, 0.48f), FVector2D(0.24f, 0.70f), FVector2D(-0.34f, 0.64f) }, true);
			const float Ox = -0.16f;
			const float Oy = 0.08f;
			if (Dots == 1) { P.Circ(Ox + 0.12f, Oy, DotR * 1.25f, true); }
			else if (Dots == 2) { P.Circ(Ox - 0.18f * Spread, Oy - 0.12f, DotR, true); P.Circ(Ox + 0.26f * Spread, Oy + 0.16f, DotR, true); }
			else if (Dots == 3) { P.Circ(Ox - 0.16f * Spread, Oy - 0.16f, DotR, true); P.Circ(Ox + 0.22f * Spread, Oy - 0.06f, DotR, true); P.Circ(Ox + 0.02f, Oy + 0.24f, DotR, true); }
			else { P.Circ(Ox - 0.22f * Spread, Oy - 0.14f, DotR, true); P.Circ(Ox + 0.22f * Spread, Oy - 0.16f, DotR, true); P.Circ(Ox - 0.12f * Spread, Oy + 0.22f, DotR, true); P.Circ(Ox + 0.24f * Spread, Oy + 0.18f, DotR, true); }
		}

		void DrawCrystalGlyph(const FIconPen& P)
		{
			P.Poly({ FVector2D(-0.62f, -0.28f), FVector2D(-0.28f, -0.76f), FVector2D(0.30f, -0.76f), FVector2D(0.62f, -0.28f), FVector2D(0.0f, 0.82f) }, true);
			P.L(-0.62f, -0.28f, 0.62f, -0.28f);
			P.L(-0.28f, -0.76f, -0.16f, -0.28f);
			P.L(0.30f, -0.76f, 0.16f, -0.28f);
			P.L(-0.16f, -0.28f, 0.0f, 0.82f);
			P.L(0.16f, -0.28f, 0.0f, 0.82f);
		}

		void DrawCubeGlyph(const FIconPen& P, bool bBrick)
		{
			P.Poly({ FVector2D(0.0f, -0.84f), FVector2D(0.76f, -0.42f), FVector2D(0.76f, 0.44f), FVector2D(0.0f, 0.86f), FVector2D(-0.76f, 0.44f), FVector2D(-0.76f, -0.42f) }, true);
			P.L(0.0f, -0.84f, 0.0f, 0.0f);
			P.L(0.0f, 0.0f, 0.76f, -0.42f);
			P.L(0.0f, 0.0f, -0.76f, -0.42f);
			if (bBrick)
			{
				P.L(-0.38f, 0.22f, 0.0f, 0.44f, 0.8f);
				P.L(0.38f, 0.22f, 0.0f, 0.44f, 0.8f);
			}
		}

		void DrawLogGlyph(const FIconPen& P)
		{
			P.Poly({ FVector2D(-0.82f, -0.36f), FVector2D(0.42f, -0.36f), FVector2D(0.46f, 0.36f), FVector2D(-0.82f, 0.36f) }, true);
			P.Arc(0.46f, 0.0f, 0.3f, 0.36f, -90.0f, 90.0f, 12);
			P.Circ(-0.5f, 0.0f, 0.22f, false);
		}

		void DrawRockGlyph(const FIconPen& P, int32 Dots, float DotR)
		{
			P.Poly({ FVector2D(-0.72f, 0.30f), FVector2D(-0.52f, -0.28f), FVector2D(-0.08f, -0.58f), FVector2D(0.42f, -0.48f), FVector2D(0.76f, -0.02f), FVector2D(0.70f, 0.48f), FVector2D(0.24f, 0.70f), FVector2D(-0.34f, 0.64f) }, true);
			if (Dots > 0)
			{
				P.Circ(-0.14f, 0.06f, DotR, true);
				if (Dots > 1) { P.Circ(0.26f, 0.22f, DotR * 0.85f, true); }
				if (Dots > 2) { P.Circ(0.24f, -0.2f, DotR * 0.85f, true); }
			}
		}
	}

	/**
	 * Stage 5.6 wheel glyph: tire + rim + hub + spokes. Tier 0 = 1x1 (thin tire, 4 spokes, small suspension strut),
	 * tier 1 = 3x3 (medium tire, 6 spokes, tread ticks), tier 2 = 5x5 (fat tire with bead-lock dots, 8 spokes, heavy lugs).
	 */
	void DrawWheelIconGlyph(const FIconPen& P, int32 Tier)
	{
		const float CY = (Tier == 2) ? 0.04f : 0.10f;
		const float Outer = (Tier == 0) ? 0.72f : ((Tier == 1) ? 0.82f : 0.86f);
		const float Rim = (Tier == 0) ? 0.48f : ((Tier == 1) ? 0.46f : 0.44f);
		const float Hub = (Tier == 0) ? 0.15f : ((Tier == 1) ? 0.17f : 0.19f);
		const int32 Spokes = (Tier == 0) ? 4 : ((Tier == 1) ? 6 : 8);
		// tire
		P.Arc(0.0f, CY, Outer, Outer, 0.0f, 360.0f, 32, Tier == 2 ? 1.45f : 1.15f);
		// rim
		P.Circ(0.0f, CY, Rim, false);
		// hub
		P.Circ(0.0f, CY, Hub, true);
		// spokes (offset half-step so they never overlap the hub centre line)
		for (int32 i = 0; i < Spokes; ++i)
		{
			const float A = 2.0f * PI * (static_cast<float>(i) + 0.5f) / static_cast<float>(Spokes);
			const float Cs = FMath::Cos(A);
			const float Sn = FMath::Sin(A);
			P.L(Cs * (Hub + 0.02f), CY + Sn * (Hub + 0.02f), Cs * (Rim - 0.02f), CY + Sn * (Rim - 0.02f), Tier == 2 ? 1.1f : 0.85f);
		}
		if (Tier == 1)
		{
			// chunky tread ticks on the sidewall
			for (int32 i = 0; i < 8; ++i)
			{
				const float A = PI * 0.25f * static_cast<float>(i);
				const float Cs = FMath::Cos(A);
				const float Sn = FMath::Sin(A);
				P.L(Cs * (Outer - 0.12f), CY + Sn * (Outer - 0.12f), Cs * (Outer + 0.04f), CY + Sn * (Outer + 0.04f), 0.8f);
			}
		}
		else if (Tier == 2)
		{
			// heavy lugs + bead-lock dots between rim and tire
			for (int32 i = 0; i < 8; ++i)
			{
				const float A = PI * 0.25f * static_cast<float>(i);
				const float Cs = FMath::Cos(A);
				const float Sn = FMath::Sin(A);
				P.L(Cs * (Outer - 0.14f), CY + Sn * (Outer - 0.14f), Cs * (Outer + 0.05f), CY + Sn * (Outer + 0.05f), 1.1f);
				P.Circ(Cs * (Rim + 0.11f), CY + Sn * (Rim + 0.11f), 0.035f, true);
			}
		}
		else
		{
			// 1x1: tiny suspension strut above the tire
			P.L(0.0f, -0.92f, 0.0f, CY - Outer, 1.0f);
			P.L(-0.22f, -0.90f, 0.22f, -0.90f, 1.1f);
		}
	}

	/**
	 * Stage 5.6 track glyph: caterpillar belt loop with road wheels inside. Tier 0 = 1x5 (slim loop, 3 rollers),
	 * tier 1 = 2x9 (medium loop, 5 rollers + end idlers), tier 2 = 3x16 (tall loop, 7 road wheels + drive sprocket).
	 */
	void DrawTrackIconGlyph(const FIconPen& P, int32 Tier)
	{
		const float X0 = -0.90f;
		const float X1 = 0.90f;
		const float HalfH = (Tier == 0) ? 0.30f : ((Tier == 1) ? 0.44f : 0.58f);
		const float Belt = 0.12f;
		// outer belt + inner belt (thickness)
		P.StrokeRect(X0, -HalfH, X1, HalfH, HalfH);
		P.StrokeRect(X0 + Belt, -HalfH + Belt, X1 - Belt, HalfH - Belt, FMath::Max(0.04f, HalfH - Belt));
		if (Tier == 0)
		{
			// 3 road rollers
			for (int32 i = 0; i < 3; ++i)
			{
				const float RX = -0.48f + 0.48f * static_cast<float>(i);
				P.Circ(RX, 0.0f, 0.11f, false);
				P.Circ(RX, 0.0f, 0.04f, true);
			}
			// top tread notches
			for (int32 i = 0; i < 4; ++i)
			{
				const float TX = -0.54f + 0.36f * static_cast<float>(i);
				P.L(TX, -HalfH, TX, -HalfH + 0.10f, 0.85f);
			}
		}
		else if (Tier == 1)
		{
			// 5 road rollers + end idlers
			for (int32 i = 0; i < 5; ++i)
			{
				const float RX = -0.56f + 0.28f * static_cast<float>(i);
				P.Circ(RX, 0.04f, 0.12f, false);
				P.Circ(RX, 0.04f, 0.045f, true);
			}
			// tread bars on top and bottom
			for (int32 i = 0; i < 6; ++i)
			{
				const float TX = -0.60f + 0.24f * static_cast<float>(i);
				P.L(TX, -HalfH, TX, -HalfH + 0.11f, 0.9f);
				P.L(TX, HalfH, TX, HalfH - 0.11f, 0.9f);
			}
		}
		else
		{
			// tall track: 7 small road wheels along the bottom + raised drive sprocket
			for (int32 i = 0; i < 7; ++i)
			{
				const float RX = -0.60f + 0.20f * static_cast<float>(i);
				P.Circ(RX, 0.24f, 0.095f, false);
				P.Circ(RX, 0.24f, 0.035f, true);
			}
			P.Circ(-0.52f, -0.22f, 0.14f, false);
			P.Circ(-0.52f, -0.22f, 0.055f, true);
			P.Circ(0.52f, -0.22f, 0.14f, false);
			P.Circ(0.52f, -0.22f, 0.055f, true);
			// tread bars
			for (int32 i = 0; i < 6; ++i)
			{
				const float TX = -0.58f + 0.232f * static_cast<float>(i);
				P.L(TX, -HalfH, TX, -HalfH + 0.11f, 0.9f);
				P.L(TX, HalfH, TX, HalfH - 0.11f, 0.9f);
			}
		}
	}

	void DrawIcon(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Center, float Size, FName IconId, const FLinearColor& Color, float Thickness)
	{
		if (Size <= 1.0f || Color.A <= 0.001f)
		{
			return;
		}
		const FIconPen P{ Out, Layer, Geo, static_cast<float>(Center.X), static_cast<float>(Center.Y), Size * 0.5f, FMath::Max(1.0f, Thickness), Color };
		const FString Id = IconId.ToString().ToLower();

		// ---- UI icons
		if (Id == TEXT("play"))
		{
			P.ScanFill({ FVector2D(-0.52f, -0.74f), FVector2D(0.84f, 0.0f), FVector2D(-0.52f, 0.74f) });
		}
		else if (Id == TEXT("save"))
		{
			P.Poly({ FVector2D(-0.78f, -0.42f), FVector2D(-0.42f, -0.78f), FVector2D(0.78f, -0.78f), FVector2D(0.78f, 0.78f), FVector2D(-0.78f, 0.78f) }, true);
			P.FillRect(-0.36f, -0.78f, 0.34f, -0.34f);
			P.StrokeRect(-0.44f, 0.08f, 0.44f, 0.78f, 0.06f);
		}
		else if (Id == TEXT("globe"))
		{
			P.Circ(0.0f, 0.0f, 0.84f, false);
			P.Arc(0.0f, 0.0f, 0.38f, 0.84f, 0.0f, 360.0f, 28);
			P.L(-0.84f, 0.0f, 0.84f, 0.0f, 0.9f);
			P.L(-0.68f, -0.42f, 0.68f, -0.42f, 0.85f);
			P.L(-0.68f, 0.42f, 0.68f, 0.42f, 0.85f);
		}
		else if (Id == TEXT("gear"))
		{
			P.Circ(0.0f, 0.0f, 0.30f, false);
			P.Circ(0.0f, 0.0f, 0.58f, false);
			for (int32 i = 0; i < 8; ++i)
			{
				const float A = FMath::DegreesToRadians(22.5f + 45.0f * static_cast<float>(i));
				const float Cs = FMath::Cos(A);
				const float Sn = FMath::Sin(A);
				P.L(Cs * 0.58f, Sn * 0.58f, Cs * 0.88f, Sn * 0.88f, 1.3f);
			}
		}
		else if (Id == TEXT("user"))
		{
			P.Circ(0.0f, -0.42f, 0.34f, false);
			P.Arc(0.0f, 0.98f, 0.74f, 0.66f, 180.0f, 360.0f, 24);
		}
		else if (Id == TEXT("exit"))
		{
			P.Poly({ FVector2D(0.06f, -0.78f), FVector2D(-0.80f, -0.78f), FVector2D(-0.80f, 0.78f), FVector2D(0.06f, 0.78f) });
			P.L(-0.28f, 0.0f, 0.82f, 0.0f);
			P.Poly({ FVector2D(0.46f, -0.36f), FVector2D(0.82f, 0.0f), FVector2D(0.46f, 0.36f) });
		}
		else if (Id == TEXT("bag"))
		{
			P.StrokeRect(-0.68f, -0.22f, 0.68f, 0.80f, 0.16f);
			P.Arc(0.0f, -0.20f, 0.36f, 0.42f, 180.0f, 360.0f, 16);
		}
		else if (Id == TEXT("craft"))
		{
			// Wrench.
			P.L(-0.72f, 0.72f, 0.28f, -0.28f, 1.5f);
			P.Arc(0.50f, -0.50f, 0.34f, 0.34f, 105.0f, 320.0f, 20, 1.5f);
		}
		else if (Id == TEXT("build") || Id == TEXT("hammer"))
		{
			DrawHammerGlyph(P, false);
		}
		else if (Id == TEXT("chat"))
		{
			P.StrokeRect(-0.86f, -0.76f, 0.86f, 0.44f, 0.26f);
			P.Poly({ FVector2D(-0.42f, 0.44f), FVector2D(-0.52f, 0.84f), FVector2D(-0.06f, 0.44f) });
			P.L(-0.44f, -0.34f, 0.44f, -0.34f, 0.9f);
			P.L(-0.44f, -0.02f, 0.24f, -0.02f, 0.9f);
		}
		else if (Id == TEXT("close"))
		{
			P.L(-0.64f, -0.64f, 0.64f, 0.64f, 1.25f);
			P.L(0.64f, -0.64f, -0.64f, 0.64f, 1.25f);
		}
		else if (Id == TEXT("back"))
		{
			P.L(0.72f, 0.0f, -0.70f, 0.0f, 1.15f);
			P.Poly({ FVector2D(-0.24f, -0.46f), FVector2D(-0.70f, 0.0f), FVector2D(-0.24f, 0.46f) }, false, 1.15f);
		}
		else if (Id == TEXT("trash"))
		{
			P.L(-0.76f, -0.50f, 0.76f, -0.50f);
			P.Poly({ FVector2D(-0.28f, -0.50f), FVector2D(-0.28f, -0.78f), FVector2D(0.28f, -0.78f), FVector2D(0.28f, -0.50f) });
			P.Poly({ FVector2D(-0.56f, -0.50f), FVector2D(-0.44f, 0.78f), FVector2D(0.44f, 0.78f), FVector2D(0.56f, -0.50f) });
			P.L(-0.18f, -0.22f, -0.14f, 0.50f, 0.85f);
			P.L(0.18f, -0.22f, 0.14f, 0.50f, 0.85f);
		}
		else if (Id == TEXT("plus"))
		{
			P.L(-0.66f, 0.0f, 0.66f, 0.0f, 1.15f);
			P.L(0.0f, -0.66f, 0.0f, 0.66f, 1.15f);
		}
		else if (Id == TEXT("minus"))
		{
			P.L(-0.66f, 0.0f, 0.66f, 0.0f, 1.15f);
		}
		else if (Id == TEXT("check"))
		{
			P.Poly({ FVector2D(-0.70f, 0.04f), FVector2D(-0.20f, 0.54f), FVector2D(0.74f, -0.50f) }, false, 1.2f);
		}
		else if (Id == TEXT("lock"))
		{
			P.StrokeRect(-0.62f, -0.08f, 0.62f, 0.80f, 0.14f);
			P.Arc(0.0f, -0.10f, 0.38f, 0.46f, 180.0f, 360.0f, 16);
			P.Circ(0.0f, 0.36f, 0.10f, true);
		}
		else if (Id == TEXT("heart"))
		{
			ExoUI::DrawCircle(Out, Layer, Geo, P.P(-0.34f, -0.20f), 0.38f * P.H, Color);
			ExoUI::DrawCircle(Out, Layer, Geo, P.P(0.34f, -0.20f), 0.38f * P.H, Color);
			P.ScanFill({ FVector2D(-0.70f, -0.06f), FVector2D(0.70f, -0.06f), FVector2D(0.0f, 0.82f) });
		}
		else if (Id == TEXT("drop"))
		{
			TArray<FVector2D> DropPoly;
			DropPoly.Reserve(22);
			DropPoly.Add(FVector2D(0.0f, -0.90f));
			for (int32 i = 0; i <= 20; ++i)
			{
				// Circle centred at (0, 0.30) radius 0.54, sweeping the lower 240 degrees.
				const float Ang = FMath::DegreesToRadians(FMath::Lerp(-30.0f, 210.0f, static_cast<float>(i) / 20.0f));
				DropPoly.Add(FVector2D(FMath::Cos(Ang) * 0.54f, 0.30f + FMath::Sin(Ang) * 0.54f));
			}
			P.ScanFill(DropPoly);
		}
		else if (Id == TEXT("bolt"))
		{
			P.ScanFill({ FVector2D(0.18f, -0.92f), FVector2D(-0.56f, 0.14f), FVector2D(-0.06f, 0.14f), FVector2D(-0.20f, 0.92f), FVector2D(0.56f, -0.16f), FVector2D(0.06f, -0.16f) });
		}
		else if (Id == TEXT("wifi"))
		{
			P.Circ(0.0f, 0.62f, 0.13f, true);
			P.Arc(0.0f, 0.62f, 0.44f, 0.44f, 225.0f, 315.0f, 14, 1.1f);
			P.Arc(0.0f, 0.62f, 0.78f, 0.78f, 225.0f, 315.0f, 16, 1.1f);
			P.Arc(0.0f, 0.62f, 1.12f, 1.12f, 225.0f, 315.0f, 18, 1.1f);
		}
		else if (Id == TEXT("signal"))
		{
			P.L(-0.62f, 0.68f, -0.62f, 0.10f, 1.5f);
			P.L(-0.20f, 0.68f, -0.20f, -0.12f, 1.5f);
			P.L(0.22f, 0.68f, 0.22f, -0.36f, 1.5f);
			P.L(0.64f, 0.68f, 0.64f, -0.62f, 1.5f);
		}
		else if (Id == TEXT("search"))
		{
			P.Circ(-0.14f, -0.14f, 0.52f, false);
			P.L(0.24f, 0.24f, 0.76f, 0.76f, 1.25f);
		}
		else if (Id == TEXT("cube"))
		{
			DrawCubeGlyph(P, false);
		}
		else if (Id == TEXT("grid"))
		{
			P.StrokeRect(-0.76f, -0.76f, 0.76f, 0.76f, 0.10f);
			P.L(-0.25f, -0.76f, -0.25f, 0.76f, 0.85f);
			P.L(0.25f, -0.76f, 0.25f, 0.76f, 0.85f);
			P.L(-0.76f, -0.25f, 0.76f, -0.25f, 0.85f);
			P.L(-0.76f, 0.25f, 0.76f, 0.25f, 0.85f);
		}
		else if (Id == TEXT("rotate"))
		{
			P.Arc(0.0f, 0.0f, 0.66f, 0.66f, 30.0f, 310.0f, 26, 1.1f);
			P.Poly({ FVector2D(0.24f, 0.42f), FVector2D(0.62f, 0.50f), FVector2D(0.36f, 0.10f) }, false, 1.1f);
		}
		else if (Id == TEXT("snap"))
		{
			P.Arc(0.0f, 0.02f, 0.48f, 0.48f, 180.0f, 360.0f, 16, 1.2f);
			P.L(-0.48f, 0.02f, -0.48f, -0.62f, 1.2f);
			P.L(0.48f, 0.02f, 0.48f, -0.62f, 1.2f);
			P.L(-0.48f, -0.62f, -0.48f, -0.84f, 1.2f);
			P.L(0.48f, -0.62f, 0.48f, -0.84f, 1.2f);
		}
		else if (Id == TEXT("pickaxe"))
		{
			DrawPickaxeGlyph(P);
		}
		else if (Id == TEXT("axe"))
		{
			DrawAxeGlyph(P);
		}
		else if (Id == TEXT("compass"))
		{
			P.Circ(0.0f, 0.0f, 0.84f, false);
			P.ScanFill({ FVector2D(0.44f, -0.44f), FVector2D(-0.12f, 0.02f), FVector2D(-0.44f, 0.44f), FVector2D(0.12f, -0.02f) });
			P.Circ(0.0f, 0.0f, 0.10f, true);
		}
		else if (Id == TEXT("dot"))
		{
			P.Circ(0.0f, 0.0f, 0.46f, true);
		}
		else if (Id == TEXT("chevron_right"))
		{
			P.Poly({ FVector2D(-0.34f, -0.60f), FVector2D(0.30f, 0.0f), FVector2D(-0.34f, 0.60f) }, false, 1.15f);
		}
		else if (Id == TEXT("warning"))
		{
			P.Poly({ FVector2D(-0.86f, 0.72f), FVector2D(0.0f, -0.80f), FVector2D(0.86f, 0.72f) }, true);
			P.L(0.0f, -0.28f, 0.0f, 0.20f, 1.1f);
			P.Circ(0.0f, 0.46f, 0.09f, true);
		}
		// ---- item / building icons (monochrome variants)
		else if (Id == TEXT("stone"))
		{
			DrawRockGlyph(P, 0, 0.0f);
		}
		else if (Id == TEXT("soil") || Id == TEXT("sand"))
		{
			P.ScanFill({ FVector2D(-0.82f, 0.66f), FVector2D(-0.56f, 0.20f), FVector2D(-0.20f, -0.30f), FVector2D(0.06f, -0.20f), FVector2D(0.40f, 0.06f), FVector2D(0.64f, 0.34f), FVector2D(0.82f, 0.66f) });
			P.Circ(-0.22f, 0.38f, 0.08f, true);
			if (Id == TEXT("sand")) { P.Circ(0.24f, 0.44f, 0.07f, true); P.Circ(0.02f, 0.16f, 0.06f, true); }
		}
		else if (Id == TEXT("fiber"))
		{
			P.Arc(-0.34f, 0.72f, 0.44f, 0.80f, 250.0f, 350.0f, 12, 0.95f);
			P.Arc(0.0f, 0.74f, 0.36f, 0.90f, 262.0f, 278.0f, 8, 0.95f);
			P.Arc(0.34f, 0.72f, 0.44f, 0.72f, 190.0f, 290.0f, 12, 0.95f);
		}
		else if (Id == TEXT("log"))
		{
			DrawLogGlyph(P);
		}
		else if (Id == TEXT("plank"))
		{
			P.Poly({ FVector2D(-0.82f, 0.34f), FVector2D(-0.56f, -0.38f), FVector2D(0.82f, -0.34f), FVector2D(0.56f, 0.38f) }, true);
			P.L(-0.42f, 0.02f, 0.52f, 0.04f, 0.7f);
		}
		else if (Id == TEXT("stick"))
		{
			P.L(-0.62f, 0.74f, 0.52f, -0.62f, 1.15f);
			P.L(-0.20f, 0.10f, 0.20f, 0.18f, 0.9f);
		}
		else if (Id == TEXT("ingot") || Id == TEXT("ingot_copper") || Id == TEXT("ingot_iron") || Id == TEXT("ingot_gold"))
		{
			P.Poly({ FVector2D(-0.82f, 0.46f), FVector2D(-0.48f, -0.24f), FVector2D(0.48f, -0.24f), FVector2D(0.82f, 0.46f) }, true);
			P.L(-0.42f, -0.02f, 0.42f, -0.02f, 0.8f);
		}
		else if (Id == TEXT("nail"))
		{
			P.StrokeRect(-0.58f, -0.74f, -0.34f, -0.58f, 0.04f);
			P.L(-0.46f, -0.58f, -0.46f, 0.66f, 0.9f);
			P.StrokeRect(0.16f, -0.50f, 0.40f, -0.34f, 0.04f);
			P.L(0.28f, -0.34f, 0.28f, 0.74f, 0.9f);
		}
		else if (Id == TEXT("frame"))
		{
			P.StrokeRect(-0.76f, -0.76f, 0.76f, 0.76f, 0.06f);
			P.StrokeRect(-0.34f, -0.34f, 0.34f, 0.34f, 0.04f);
			P.L(-0.34f, -0.34f, 0.34f, 0.34f, 0.8f);
			P.L(0.34f, -0.34f, -0.34f, 0.34f, 0.8f);
		}
		else if (Id == TEXT("block_wood"))
		{
			DrawCubeGlyph(P, false);
		}
		else if (Id == TEXT("block_stone"))
		{
			DrawCubeGlyph(P, true);
		}
		else if (Id == TEXT("ore"))
		{
			DrawOreGlyph(P, 2, 0.14f, 1.0f);
		}
		else if (Id == TEXT("ore_iron") || Id == TEXT("ore_copper") || Id == TEXT("ore_silver") || Id == TEXT("ore_cobalt"))
		{
			DrawOreGlyph(P, 3, 0.13f, 1.0f);
		}
		else if (Id == TEXT("ore_gold"))
		{
			DrawOreGlyph(P, 1, 0.22f, 1.0f);
		}
		else if (Id == TEXT("ore_uranium") || Id == TEXT("ore_philonite"))
		{
			DrawOreGlyph(P, 4, 0.10f, 1.0f);
		}
		else if (Id == TEXT("gem") || Id == TEXT("gem_green") || Id == TEXT("gem_blue"))
		{
			DrawCrystalGlyph(P);
		}
		else if (Id == TEXT("tool_pickaxe"))
		{
			DrawPickaxeGlyph(P);
		}
		else if (Id == TEXT("tool_axe"))
		{
			DrawAxeGlyph(P);
		}
		else if (Id == TEXT("tool_hammer"))
		{
			DrawHammerGlyph(P, false);
		}
		else if (Id == TEXT("tool_mallet"))
		{
			DrawHammerGlyph(P, true);
		}
		// Stage 5.1 drill tools (tier 1..4): vector fallback / GetIconId calls; hotbar + inventory use the atlas cells below.
		else if (Id == TEXT("tool_drill_1") || Id == TEXT("tool_drill_2") || Id == TEXT("tool_drill_3") || Id == TEXT("tool_drill_4"))
		{
			DrawDrillGlyph(P, Id == TEXT("tool_drill_1") ? 0 : (Id == TEXT("tool_drill_2") ? 1 : (Id == TEXT("tool_drill_3") ? 2 : 3)));
		}
		// ---- Stage 5 construction block icons (vector glyphs; drawn on the rounded tile fallback of DrawItemIcon)
		else if (Id == TEXT("wall_wood"))
		{
			P.StrokeRect(-0.80f, -0.62f, 0.80f, 0.62f, 0.06f);
			for (int32 i = 1; i < 4; ++i)
			{
				P.L(-0.80f, -0.62f + 0.31f * (float)i, 0.80f, -0.62f + 0.31f * (float)i, 0.75f);
			}
			P.L(-0.22f, -0.62f, -0.22f, -0.31f, 0.7f);
			P.L(0.24f, -0.31f, 0.24f, 0.0f, 0.7f);
			P.L(-0.24f, 0.0f, -0.24f, 0.31f, 0.7f);
			P.L(0.20f, 0.31f, 0.20f, 0.62f, 0.7f);
		}
		else if (Id == TEXT("wall_stone"))
		{
			P.StrokeRect(-0.80f, -0.62f, 0.80f, 0.62f, 0.06f);
			P.L(-0.80f, -0.21f, 0.80f, -0.21f, 0.75f);
			P.L(-0.80f, 0.21f, 0.80f, 0.21f, 0.75f);
			P.L(-0.26f, -0.62f, -0.26f, -0.21f, 0.7f);
			P.L(0.30f, -0.62f, 0.30f, -0.21f, 0.7f);
			P.L(-0.48f, -0.21f, -0.48f, 0.21f, 0.7f);
			P.L(0.02f, -0.21f, 0.02f, 0.21f, 0.7f);
			P.L(0.50f, -0.21f, 0.50f, 0.21f, 0.7f);
			P.L(-0.26f, 0.21f, -0.26f, 0.62f, 0.7f);
			P.L(0.30f, 0.21f, 0.30f, 0.62f, 0.7f);
		}
		else if (Id == TEXT("floor_wood") || Id == TEXT("floor_stone"))
		{
			P.Poly({ FVector2D(-0.86f, 0.20f), FVector2D(0.50f, -0.34f), FVector2D(0.86f, -0.10f), FVector2D(-0.50f, 0.44f) }, true);
			P.Poly({ FVector2D(-0.86f, 0.20f), FVector2D(-0.50f, 0.44f), FVector2D(-0.50f, 0.66f), FVector2D(-0.86f, 0.42f) }, true);
			P.Poly({ FVector2D(-0.50f, 0.44f), FVector2D(0.86f, -0.10f), FVector2D(0.86f, 0.12f), FVector2D(-0.50f, 0.66f) }, true);
			if (Id == TEXT("floor_wood"))
			{
				P.L(-0.56f, 0.28f, 0.62f, -0.16f, 0.7f);
				P.L(-0.22f, 0.40f, 0.80f, 0.02f, 0.7f);
			}
			else
			{
				P.L(-0.42f, 0.02f, 0.14f, 0.32f, 0.7f);
				P.L(0.12f, -0.20f, 0.66f, 0.10f, 0.7f);
			}
		}
		else if (Id == TEXT("ceiling_wood") || Id == TEXT("ceiling_stone"))
		{
			P.Poly({ FVector2D(-0.86f, -0.22f), FVector2D(-0.50f, -0.46f), FVector2D(0.86f, 0.12f), FVector2D(0.50f, 0.36f) }, true);
			P.Poly({ FVector2D(-0.86f, -0.22f), FVector2D(-0.50f, -0.46f), FVector2D(-0.50f, -0.24f), FVector2D(-0.86f, 0.0f) }, true);
			P.Poly({ FVector2D(-0.50f, -0.46f), FVector2D(0.86f, 0.12f), FVector2D(0.86f, 0.34f), FVector2D(-0.50f, -0.24f) }, true);
			P.L(-0.28f, 0.14f, -0.28f, 0.44f, 0.85f);
			P.L(0.30f, 0.38f, 0.30f, 0.68f, 0.85f);
		}
		else if (Id == TEXT("corner_wood") || Id == TEXT("corner_stone"))
		{
			P.Poly({ FVector2D(-0.62f, -0.84f), FVector2D(-0.26f, -0.84f), FVector2D(-0.26f, 0.44f), FVector2D(0.84f, 0.44f), FVector2D(0.84f, 0.80f), FVector2D(-0.62f, 0.80f) }, true);
			P.L(-0.44f, -0.84f, -0.44f, 0.62f, 0.65f);
			P.L(-0.44f, 0.62f, 0.84f, 0.62f, 0.65f);
		}
		else if (Id == TEXT("stairs_wood") || Id == TEXT("stairs_stone"))
		{
			P.Poly({ FVector2D(-0.80f, 0.76f), FVector2D(-0.80f, 0.24f), FVector2D(-0.30f, 0.24f), FVector2D(-0.30f, -0.26f), FVector2D(0.30f, -0.26f), FVector2D(0.30f, -0.76f), FVector2D(0.80f, -0.76f), FVector2D(0.80f, 0.76f) }, true);
			P.L(-0.55f, 0.24f, -0.30f, 0.24f, 0.6f);
			P.L(-0.05f, -0.26f, 0.30f, -0.26f, 0.6f);
		}
		else if (Id == TEXT("slope_wood") || Id == TEXT("slope_stone"))
		{
			P.Poly({ FVector2D(-0.80f, 0.76f), FVector2D(0.80f, 0.76f), FVector2D(0.80f, -0.76f) }, true);
			P.L(-0.26f, 0.76f, 0.30f, 0.20f, 0.65f);
			P.L(0.22f, 0.76f, 0.58f, 0.40f, 0.65f);
		}
		else if (Id == TEXT("pipe"))
		{
			P.StrokeRect(-0.86f, -0.46f, -0.60f, 0.46f, 0.08f);
			P.StrokeRect(0.60f, -0.46f, 0.86f, 0.46f, 0.08f);
			P.L(-0.60f, -0.26f, 0.60f, -0.26f, 1.1f);
			P.L(-0.60f, 0.26f, 0.60f, 0.26f, 1.1f);
			P.L(-0.24f, -0.26f, -0.24f, 0.26f, 0.55f);
			P.L(0.24f, -0.26f, 0.24f, 0.26f, 0.55f);
		}
		else if (Id == TEXT("container"))
		{
			P.StrokeRect(-0.78f, -0.62f, 0.78f, 0.62f, 0.08f);
			P.StrokeRect(-0.62f, -0.46f, 0.62f, 0.46f, 0.04f);
			P.L(-0.36f, -0.46f, -0.36f, 0.46f, 0.8f);
			P.L(0.36f, -0.46f, 0.36f, 0.46f, 0.8f);
			P.FillRect(-0.10f, -0.08f, 0.10f, 0.08f);
		}
		else if (Id == TEXT("battery_large") || Id == TEXT("battery_small"))
		{
			const bool bSmall = Id == TEXT("battery_small");
			const float HX = bSmall ? 0.36f : 0.54f;
			const float Top = -0.42f;
			P.StrokeRect(-HX, Top, HX, 0.80f, 0.10f);
			P.StrokeRect(-0.20f, -0.76f, -0.06f, Top, 0.03f);
			P.StrokeRect(0.06f, -0.76f, 0.20f, Top, 0.03f);
			if (!bSmall)
			{
				P.L(0.0f, Top, 0.0f, 0.80f, 0.6f);
				P.ScanFill({ FVector2D(-0.26f, -0.16f), FVector2D(-0.42f, 0.14f), FVector2D(-0.27f, 0.14f), FVector2D(-0.34f, 0.46f), FVector2D(-0.08f, 0.06f), FVector2D(-0.24f, 0.06f) });
				P.ScanFill({ FVector2D(0.26f, -0.16f), FVector2D(0.10f, 0.14f), FVector2D(0.25f, 0.14f), FVector2D(0.18f, 0.46f), FVector2D(0.44f, 0.06f), FVector2D(0.28f, 0.06f) });
			}
			else
			{
				P.FillRect(-0.22f, 0.50f, 0.22f, 0.64f);
				P.FillRect(-0.22f, 0.26f, 0.22f, 0.40f);
				P.FillRect(-0.22f, 0.02f, 0.22f, 0.16f);
			}
		}
		else if (Id == TEXT("solar"))
		{
			P.Poly({ FVector2D(-0.82f, -0.30f), FVector2D(0.42f, -0.76f), FVector2D(0.86f, -0.16f), FVector2D(-0.38f, 0.30f) }, true);
			P.L(-0.673f, -0.10f, 0.567f, -0.56f, 0.65f);
			P.L(-0.527f, 0.10f, 0.713f, -0.36f, 0.65f);
			P.L(-0.407f, -0.453f, 0.0f, 0.097f, 0.65f);
			P.L(0.007f, -0.607f, 0.383f, -0.147f, 0.65f);
			P.L(-0.38f, 0.30f, -0.38f, 0.74f, 1.0f);
			P.L(0.80f, -0.14f, 0.80f, 0.46f, 1.0f);
			P.L(-0.60f, 0.74f, -0.16f, 0.74f, 1.0f);
			P.L(0.58f, 0.46f, 0.80f, 0.46f, 1.0f);
		}
		else if (Id == TEXT("refiner"))
		{
			P.Poly({ FVector2D(-0.62f, -0.80f), FVector2D(0.62f, -0.80f), FVector2D(0.24f, -0.34f), FVector2D(-0.24f, -0.34f) }, true);
			P.StrokeRect(-0.70f, -0.34f, 0.70f, 0.76f, 0.08f);
			P.Circ(-0.26f, 0.08f, 0.18f, false);
			P.L(-0.26f, 0.08f, -0.14f, -0.04f, 0.9f);
			P.FillRect(0.12f, -0.10f, 0.56f, 0.02f);
			P.FillRect(0.12f, 0.14f, 0.42f, 0.26f);
			P.L(-0.70f, 0.52f, 0.70f, 0.52f, 0.75f);
		}
		else if (Id == TEXT("assembler"))
		{
			P.StrokeRect(-0.78f, 0.48f, 0.78f, 0.82f, 0.06f);
			P.L(-0.30f, 0.48f, -0.44f, -0.10f, 1.25f);
			P.L(-0.44f, -0.10f, 0.28f, -0.52f, 1.25f);
			P.L(0.28f, -0.52f, 0.56f, -0.06f, 1.05f);
			P.Circ(-0.30f, 0.48f, 0.15f, false);
			P.Circ(-0.44f, -0.10f, 0.13f, false);
			P.Circ(0.28f, -0.52f, 0.13f, false);
			P.Poly({ FVector2D(0.44f, -0.02f), FVector2D(0.38f, 0.22f), FVector2D(0.54f, 0.22f), FVector2D(0.68f, -0.02f) });
		}
		// ---- Stage 5.2 block icons (vector glyphs; drawn on the rounded tile fallback of DrawItemIcon)
		else if (Id == TEXT("block_iron"))
		{
			// Riveted iron sheathing cube: isometric cube with panel seams and rivets.
			P.Poly({ FVector2D(0.0f, -0.82f), FVector2D(0.78f, -0.42f), FVector2D(0.78f, 0.44f), FVector2D(0.0f, 0.84f), FVector2D(-0.78f, 0.44f), FVector2D(-0.78f, -0.42f) }, true);
			P.L(0.0f, -0.82f, 0.0f, 0.04f, 0.9f);
			P.L(0.0f, 0.04f, 0.78f, -0.42f, 0.9f);
			P.L(0.0f, 0.04f, -0.78f, -0.42f, 0.9f);
			P.L(-0.78f, 0.02f, 0.78f, 0.02f, 0.7f);
			P.L(-0.42f, 0.26f, -0.42f, 0.64f, 0.7f);
			P.L(0.42f, 0.26f, 0.42f, 0.64f, 0.7f);
			P.Circ(-0.42f, -0.10f, 0.07f, true);
			P.Circ(0.42f, -0.10f, 0.07f, true);
			P.Circ(-0.42f, 0.44f, 0.07f, true);
			P.Circ(0.42f, 0.44f, 0.07f, true);
			P.Circ(0.0f, -0.48f, 0.07f, true);
		}
		else if (Id == TEXT("frame_iron"))
		{
			// Iron frame: open steel cube skeleton with diagonal braces and gusset plates.
			P.Poly({ FVector2D(0.0f, -0.84f), FVector2D(0.80f, -0.42f), FVector2D(0.80f, 0.44f), FVector2D(0.0f, 0.86f), FVector2D(-0.80f, 0.44f), FVector2D(-0.80f, -0.42f) }, true, 1.2f);
			P.L(0.0f, -0.84f, 0.0f, 0.02f, 0.9f);
			P.L(0.0f, 0.02f, 0.80f, -0.42f, 0.9f);
			P.L(0.0f, 0.02f, -0.80f, -0.42f, 0.9f);
			P.L(0.0f, 0.02f, 0.0f, 0.86f, 0.9f);
			P.L(-0.80f, 0.44f, 0.0f, 0.86f, 0.65f);
			P.L(0.0f, 0.86f, 0.80f, 0.44f, 0.65f);
			P.Circ(-0.80f, -0.42f, 0.10f, true);
			P.Circ(0.80f, -0.42f, 0.10f, true);
			P.Circ(0.0f, 0.86f, 0.10f, true);
			P.Circ(0.0f, 0.02f, 0.08f, true);
		}
		else if (Id == TEXT("pipe_corner"))
		{
			// 90-degree elbow: thick vertical + horizontal runs with an elbow joint and end flanges.
			P.L(-0.42f, 0.86f, -0.42f, -0.42f, 2.2f);
			P.L(-0.42f, -0.42f, 0.86f, -0.42f, 2.2f);
			P.Circ(-0.42f, -0.42f, 0.24f, true);
			P.L(-0.70f, 0.78f, -0.14f, 0.78f, 2.6f);
			P.L(0.78f, -0.70f, 0.78f, -0.14f, 2.6f);
		}
		else if (Id == TEXT("pipe_t"))
		{
			// T-junction: straight horizontal run with a branch going down.
			P.L(-0.88f, -0.26f, 0.88f, -0.26f, 2.2f);
			P.L(0.0f, -0.26f, 0.0f, 0.86f, 2.2f);
			P.Circ(0.0f, -0.26f, 0.24f, true);
			P.L(-0.78f, -0.54f, -0.78f, 0.02f, 2.6f);
			P.L(0.78f, -0.54f, 0.78f, 0.02f, 2.6f);
			P.L(-0.28f, 0.78f, 0.28f, 0.78f, 2.6f);
		}
		else if (Id == TEXT("pipe_x"))
		{
			// Four-way cross: horizontal + vertical runs meeting in the centre.
			P.L(-0.88f, 0.0f, 0.88f, 0.0f, 2.2f);
			P.L(0.0f, -0.88f, 0.0f, 0.88f, 2.2f);
			P.Circ(0.0f, 0.0f, 0.25f, true);
			P.L(-0.78f, -0.28f, -0.78f, 0.28f, 2.6f);
			P.L(0.78f, -0.28f, 0.78f, 0.28f, 2.6f);
			P.L(-0.28f, -0.78f, 0.28f, -0.78f, 2.6f);
			P.L(-0.28f, 0.78f, 0.28f, 0.78f, 2.6f);
		}
		else if (Id == TEXT("pipe_corner_t"))
		{
			// Three-way corner (+X, +Y, +Z): isometric Y with three flanged ports.
			P.L(0.0f, 0.14f, 0.0f, -0.82f, 2.2f);
			P.L(0.0f, 0.14f, -0.78f, 0.56f, 2.2f);
			P.L(0.0f, 0.14f, 0.78f, 0.56f, 2.2f);
			P.Circ(0.0f, 0.14f, 0.25f, true);
			P.L(-0.32f, -0.78f, 0.32f, -0.78f, 2.6f);
			P.L(-0.94f, 0.34f, -0.68f, 0.80f, 2.6f);
			P.L(0.94f, 0.34f, 0.68f, 0.80f, 2.6f);
		}
		else if (Id == TEXT("block_turbine"))
		{
			// Small wind turbine: tapered tower + nacelle + three-blade rotor.
			P.L(0.0f, 0.88f, 0.0f, -0.10f, 1.7f);
			P.L(-0.30f, 0.88f, 0.30f, 0.88f, 1.9f);
			P.L(-0.22f, 0.62f, 0.22f, 0.62f, 0.8f);
			P.Circ(0.0f, -0.12f, 0.14f, true);
			for (int32 i = 0; i < 3; ++i)
			{
				const float A = FMath::DegreesToRadians(-90.0f + 120.0f * static_cast<float>(i));
				const float Dx = FMath::Cos(A);
				const float Dy = FMath::Sin(A);
				P.L(Dx * 0.14f, -0.12f + Dy * 0.14f, Dx * 0.74f, -0.12f + Dy * 0.74f, 1.5f);
			}
		}
		else if (Id == TEXT("block_hydro"))
		{
			// Stage 5.8 hydro generator: turbine housing arch + generator house on top + runner with blades + water waves.
			P.StrokeRect(-0.72f, -0.24f, 0.72f, 0.46f, 0.10f);   // turbine housing
			P.StrokeRect(-0.34f, 0.50f, 0.34f, 0.82f, 0.09f);    // generator house on top
			P.L(0.0f, -0.10f, 0.0f, -0.34f, 1.4f);               // shaft from housing to runner
			P.Circ(0.0f, -0.42f, 0.22f, false);                  // runner rim
			P.Circ(0.0f, -0.42f, 0.07f, true);                   // hub
			P.L(-0.20f, -0.42f, 0.20f, -0.42f, 1.1f);            // blades (cross)
			P.L(0.0f, -0.62f, 0.0f, -0.22f, 1.1f);
			// water waves under / through the runner
			for (int32 w = 0; w < 2; ++w)
			{
				const float Y = -0.76f - 0.16f * static_cast<float>(w);
				const float X0 = (w == 0) ? -0.92f : -0.62f;
				const float X1 = (w == 0) ? 0.92f : 0.62f;
				P.L(X0, Y, X0 + 0.16f, Y - 0.09f, 0.95f);
				P.L(X0 + 0.16f, Y - 0.09f, X0 + 0.32f, Y, 0.95f);
				P.L(X0 + 0.32f, Y, X0 + 0.48f, Y - 0.09f, 0.95f);
				if (w == 0)
				{
					P.L(X0 + 0.48f, Y - 0.09f, X1, Y, 0.95f);
				}
			}
		}
		else if (Id == TEXT("block_advanced_assembler"))
		{
			// Advanced assembler: heavy chassis, two-link robotic arm with effector + calibration spark.
			P.StrokeRect(-0.82f, 0.56f, 0.82f, 0.86f, 0.06f);
			P.Circ(-0.52f, 0.70f, 0.05f, true);
			P.Circ(-0.22f, 0.70f, 0.05f, true);
			P.L(-0.52f, 0.56f, -0.52f, 0.30f, 1.7f);
			P.Circ(-0.52f, 0.30f, 0.14f, false);
			P.L(-0.52f, 0.30f, -0.06f, -0.34f, 1.3f);
			P.Circ(-0.06f, -0.34f, 0.14f, false);
			P.L(-0.06f, -0.34f, 0.46f, -0.06f, 1.1f);
			P.Poly({ FVector2D(0.54f, -0.28f), FVector2D(0.78f, -0.06f), FVector2D(0.54f, 0.16f), FVector2D(0.30f, -0.06f) }, true, 1.0f);
			P.Circ(0.54f, -0.06f, 0.06f, true);
			// calibration spark (advanced-only marker)
			P.L(0.30f, -0.82f, 0.30f, -0.52f, 0.95f);
			P.L(0.15f, -0.67f, 0.45f, -0.67f, 0.95f);
			P.Circ(0.78f, 0.20f, 0.07f, true);
		}
		else if (Id == TEXT("block_base_panel"))
		{
			// Base control terminal: screen with text lines + button, stand, base and antenna.
			P.StrokeRect(-0.74f, -0.82f, 0.74f, 0.26f, 0.10f);
			P.FillRect(-0.54f, -0.62f, 0.10f, -0.52f);
			P.FillRect(-0.54f, -0.40f, 0.36f, -0.30f);
			P.FillRect(-0.54f, -0.18f, 0.22f, -0.08f);
			P.Circ(0.46f, 0.02f, 0.10f, true);
			P.L(-0.30f, 0.26f, -0.42f, 0.62f, 1.6f);
			P.L(0.30f, 0.26f, 0.42f, 0.62f, 1.6f);
			P.L(-0.62f, 0.66f, 0.62f, 0.66f, 1.7f);
			P.L(0.56f, -0.82f, 0.74f, -1.0f, 0.85f);
			P.Circ(0.76f, -1.0f, 0.08f, true);
		}
		else if (Id == TEXT("block_pilot_seat"))
		{
			// Stage 5.4 pilot seat (side view, facing right): high backrest with ribs + headrest, armrest bar,
			// cushion, pedestal and base, plus a joystick with a round knob on the right.
			P.StrokeRect(-0.50f, -0.64f, 0.02f, 0.10f, 0.10f);   // backrest
			P.L(-0.42f, -0.46f, -0.06f, -0.46f, 0.75f);          // backrest ribs
			P.L(-0.42f, -0.26f, -0.06f, -0.26f, 0.75f);
			P.StrokeRect(-0.38f, -0.90f, -0.10f, -0.64f, 0.07f); // headrest
			P.L(-0.16f, -0.90f, -0.16f, -0.64f, 0.9f);           // headrest post
			P.L(-0.44f, -0.06f, 0.30f, -0.06f, 1.9f);            // armrest bar
			P.FillRound(-0.50f, 0.08f, 0.42f, 0.30f, 0.09f);     // cushion
			P.L(-0.08f, 0.30f, -0.08f, 0.78f, 1.5f);             // pedestal
			P.L(-0.48f, 0.84f, 0.44f, 0.84f, 1.9f);              // base
			P.L(0.38f, -0.06f, 0.52f, -0.42f, 1.1f);             // joystick shaft
			P.Circ(0.54f, -0.50f, 0.12f, true);                  // joystick knob
		}
		// ---- Stage 5.6 vehicle part icons (wheels & tracks; block palette tints them orange/steel on the slot tile)
		else if (Id == TEXT("block_wheel_1x1"))
		{
			DrawWheelIconGlyph(P, 0);
		}
		else if (Id == TEXT("block_wheel_3x3"))
		{
			DrawWheelIconGlyph(P, 1);
		}
		else if (Id == TEXT("block_wheel_5x5"))
		{
			DrawWheelIconGlyph(P, 2);
		}
		else if (Id == TEXT("block_track_1x5"))
		{
			DrawTrackIconGlyph(P, 0);
		}
		else if (Id == TEXT("block_track_2x9"))
		{
			DrawTrackIconGlyph(P, 1);
		}
		else if (Id == TEXT("block_track_3x16"))
		{
			DrawTrackIconGlyph(P, 2);
		}
		else if (Id == TEXT("vehicle"))
		{
			// Base panel «Движение» tab glyph: wheel with motion lines (works at 16..20 px).
			P.Circ(0.12f, 0.12f, 0.64f, false);
			P.Circ(0.12f, 0.12f, 0.22f, true);
			for (int32 i = 0; i < 4; ++i)
			{
				const float A = PI * 0.5f * static_cast<float>(i);
				const float Cs = FMath::Cos(A);
				const float Sn = FMath::Sin(A);
				P.L(0.12f + Cs * 0.24f, 0.12f + Sn * 0.24f, 0.12f + Cs * 0.62f, 0.12f + Sn * 0.62f, 0.85f);
			}
			P.L(-0.92f, -0.44f, -0.50f, -0.44f, 0.9f);
			P.L(-0.92f, 0.12f, -0.54f, 0.12f, 0.9f);
			P.L(-0.80f, 0.64f, -0.42f, 0.64f, 0.9f);
		}
		// ---- Stage 5.2 component icons (monochrome vector fallback for "comp_*"; the atlas carries the colour versions)
		else if (Id == TEXT("comp_metal_pipe"))
		{
			P.L(-0.62f, 0.62f, 0.62f, -0.62f, 2.0f);
			P.L(-0.80f, 0.40f, -0.40f, 0.80f, 2.2f);
			P.L(0.40f, -0.80f, 0.80f, -0.40f, 2.2f);
		}
		else if (Id == TEXT("comp_metal_grid"))
		{
			P.StrokeRect(-0.74f, -0.74f, 0.74f, 0.74f, 0.06f);
			P.L(-0.25f, -0.74f, -0.25f, 0.74f, 0.8f);
			P.L(0.25f, -0.74f, 0.25f, 0.74f, 0.8f);
			P.L(-0.74f, -0.25f, 0.74f, -0.25f, 0.8f);
			P.L(-0.74f, 0.25f, 0.74f, 0.25f, 0.8f);
		}
		else if (Id == TEXT("comp_copper_coil"))
		{
			P.Arc(0.0f, 0.62f, 0.62f, 0.20f, 0.0f, 360.0f, 22, 1.35f);
			P.Arc(0.0f, 0.30f, 0.62f, 0.20f, 0.0f, 360.0f, 22, 1.35f);
			P.Arc(0.0f, -0.02f, 0.62f, 0.20f, 0.0f, 360.0f, 22, 1.35f);
			P.Arc(0.0f, -0.34f, 0.62f, 0.20f, 0.0f, 360.0f, 22, 1.35f);
			P.L(-0.56f, 0.64f, -0.82f, 0.86f, 0.95f);
			P.L(0.56f, 0.64f, 0.82f, 0.86f, 0.95f);
		}
		else if (Id == TEXT("comp_bearing"))
		{
			P.Circ(0.0f, 0.0f, 0.84f, false);
			P.Circ(0.0f, 0.0f, 0.58f, false);
			P.Circ(0.0f, 0.0f, 0.28f, false);
			for (int32 i = 0; i < 6; ++i)
			{
				const float A = 2.0f * PI * static_cast<float>(i) / 6.0f;
				P.Circ(FMath::Cos(A) * 0.43f, FMath::Sin(A) * 0.43f, 0.10f, true);
			}
		}
		else if (Id == TEXT("comp_fasteners"))
		{
			P.L(-0.56f, -0.56f, 0.30f, 0.30f, 2.2f);
			P.Circ(-0.60f, -0.60f, 0.24f, true);
			P.Circ(0.52f, -0.52f, 0.28f, false);
			P.Circ(0.52f, -0.52f, 0.12f, true);
			P.Circ(-0.22f, 0.62f, 0.20f, false);
		}
		else if (Id == TEXT("comp_servo_drive"))
		{
			P.StrokeRect(-0.62f, 0.12f, 0.62f, 0.86f, 0.10f);
			P.Circ(0.0f, -0.26f, 0.28f, false);
			P.L(-0.64f, -0.64f, 0.64f, 0.06f, 1.3f);
			P.L(-0.82f, 0.34f, -0.62f, 0.34f, 0.95f);
			P.L(-0.82f, 0.58f, -0.62f, 0.58f, 0.95f);
		}
		else if (Id == TEXT("comp_energy_cell"))
		{
			P.StrokeRect(-0.44f, -0.54f, 0.44f, 0.86f, 0.12f);
			P.StrokeRect(-0.24f, -0.82f, -0.06f, -0.54f, 0.02f);
			P.StrokeRect(0.06f, -0.82f, 0.24f, -0.54f, 0.02f);
			P.ScanFill({ FVector2D(0.10f, -0.34f), FVector2D(-0.22f, 0.16f), FVector2D(-0.02f, 0.16f), FVector2D(-0.12f, 0.62f), FVector2D(0.24f, 0.04f), FVector2D(0.04f, 0.04f) });
		}
		else if (Id == TEXT("comp_composite_plate"))
		{
			P.Poly({ FVector2D(-0.82f, 0.28f), FVector2D(0.44f, -0.22f), FVector2D(0.86f, 0.06f), FVector2D(-0.40f, 0.56f) }, true, 1.1f);
			P.L(-0.82f, 0.28f, -0.72f, 0.64f, 0.9f);
			P.L(0.86f, 0.06f, 0.86f, 0.40f, 0.9f);
			P.L(-0.72f, 0.64f, 0.86f, 0.40f, 0.9f);
			P.L(-0.40f, 0.30f, 0.14f, 0.08f, 0.7f);
			P.L(-0.08f, 0.44f, 0.48f, 0.20f, 0.7f);
		}
		else if (Id == TEXT("comp_philonite_core"))
		{
			P.Circ(0.0f, 0.0f, 0.80f, false);
			P.Poly({ FVector2D(0.0f, -0.50f), FVector2D(0.30f, 0.0f), FVector2D(0.0f, 0.50f), FVector2D(-0.30f, 0.0f) }, true, 1.1f);
			P.L(0.0f, -0.50f, 0.0f, 0.50f, 0.6f);
			P.Circ(0.74f, -0.72f, 0.08f, true);
			P.Circ(-0.70f, 0.70f, 0.07f, true);
		}
		else if (Id == TEXT("comp_gyro_stabilizer"))
		{
			P.Circ(0.0f, 0.0f, 0.82f, false);
			P.Arc(0.0f, 0.0f, 0.38f, 0.82f, 0.0f, 360.0f, 24, 0.9f);
			P.Arc(0.0f, 0.0f, 0.82f, 0.34f, 0.0f, 360.0f, 24, 0.9f);
			P.Circ(0.0f, 0.0f, 0.20f, true);
		}
		else if (Id == TEXT("comp_ion_thruster"))
		{
			P.Poly({ FVector2D(-0.84f, -0.30f), FVector2D(-0.10f, -0.30f), FVector2D(0.16f, -0.62f), FVector2D(0.16f, 0.62f), FVector2D(-0.10f, 0.30f), FVector2D(-0.84f, 0.30f) }, true, 1.05f);
			P.L(0.46f, 0.0f, 0.92f, 0.0f, 1.0f);
			P.L(0.42f, -0.34f, 0.82f, -0.58f, 0.9f);
			P.L(0.42f, 0.34f, 0.82f, 0.58f, 0.9f);
		}
		// ---- Stage 5.8 silicon-chain item + glass block glyphs (vector fallback on the slot tile; no atlas cells)
		else if (Id == TEXT("silicon"))
		{
			// Silicon: cluster of three faceted crystals.
			auto Crystal = [&P](float Cx, float Cy, float R)
			{
				P.Poly({ FVector2D(Cx, Cy - R), FVector2D(Cx + R * 0.62f, Cy), FVector2D(Cx, Cy + R), FVector2D(Cx - R * 0.62f, Cy) }, false, 1.15f);
				P.L(Cx, Cy - R, Cx, Cy + R, 0.7f);
				P.L(Cx - R * 0.62f, Cy, Cx + R * 0.62f, Cy, 0.7f);
			};
			Crystal(-0.16f, 0.06f, 0.74f);
			Crystal(0.46f, 0.40f, 0.40f);
			Crystal(-0.52f, 0.50f, 0.34f);
		}
		else if (Id == TEXT("glass"))
		{
			// Glass: tilted sheet with diagonal shine strokes.
			P.Poly({ FVector2D(-0.62f, -0.76f), FVector2D(0.40f, -0.76f), FVector2D(0.68f, 0.76f), FVector2D(-0.34f, 0.76f) }, false, 1.25f);
			P.L(-0.30f, -0.42f, -0.08f, 0.18f, 1.0f);
			P.L(0.02f, -0.42f, 0.24f, 0.18f, 1.0f);
			P.L(0.14f, 0.34f, 0.30f, 0.70f, 0.72f);
			P.Poly({ FVector2D(-0.64f, -0.50f), FVector2D(-0.36f, -0.50f), FVector2D(-0.46f, -0.30f), FVector2D(-0.74f, -0.30f) }, true);
		}
		else if (Id == TEXT("solar_cell"))
		{
			// Photovoltaic cell: framed panel with 3x2 grid and two sun rays.
			P.StrokeRect(-0.80f, -0.52f, 0.72f, 0.62f, 0.10f);
			P.L(-0.28f, -0.52f, -0.28f, 0.62f, 0.85f);
			P.L(0.24f, -0.52f, 0.24f, 0.62f, 0.85f);
			P.L(-0.80f, 0.05f, 0.72f, 0.05f, 0.85f);
			P.L(0.72f, 0.62f, 0.88f, -0.62f, 0.8f);
			P.L(0.88f, -0.62f, 0.72f, -0.52f, 0.8f);
		}
		else if (Id == TEXT("processor"))
		{
			// Processor: chip body with die and pins on all four sides.
			P.StrokeRect(-0.50f, -0.50f, 0.50f, 0.50f, 0.12f);
			P.FillRect(-0.22f, -0.22f, 0.22f, 0.22f);
			for (int32 i = 0; i < 4; ++i)
			{
				const float T = -0.36f + 0.24f * static_cast<float>(i);
				P.L(T, -0.50f, T, -0.82f, 0.9f);
				P.L(T, 0.50f, T, 0.82f, 0.9f);
				P.L(-0.50f, T, -0.82f, T, 0.9f);
				P.L(0.50f, T, 0.82f, T, 0.9f);
			}
		}
		else if (Id == TEXT("block_glass"))
		{
			// Glass block: isometric cube outline, inner glass pane highlight and a bright reflection stroke.
			P.Poly({ FVector2D(0.0f, -0.84f), FVector2D(0.80f, -0.42f), FVector2D(0.80f, 0.44f), FVector2D(0.0f, 0.86f), FVector2D(-0.80f, 0.44f), FVector2D(-0.80f, -0.42f) }, false, 0.9f);
			P.L(0.0f, -0.84f, 0.0f, 0.02f, 0.8f);
			P.L(0.0f, 0.02f, 0.80f, -0.42f, 0.8f);
			P.L(0.0f, 0.02f, -0.80f, -0.42f, 0.8f);
			P.L(0.0f, 0.02f, 0.0f, 0.86f, 0.8f);
			P.L(-0.52f, -0.30f, -0.22f, 0.16f, 1.05f);
			P.L(-0.26f, -0.44f, 0.04f, 0.02f, 1.05f);
			P.L(0.22f, 0.28f, 0.46f, 0.40f, 1.05f);
		}
		else if (Id == TEXT("wall_glass"))
		{
			// Glass wall: upright framed pane (18 cm slab elevation) with reflection strokes.
			P.StrokeRect(-0.64f, -0.80f, 0.64f, 0.80f, 0.08f);
			P.L(-0.64f, -0.80f, 0.64f, 0.80f, 0.7f);
			P.L(0.64f, -0.80f, -0.64f, 0.80f, 0.7f);
			P.L(-0.36f, -0.44f, -0.36f, -0.06f, 1.0f);
			P.L(-0.14f, -0.44f, -0.14f, 0.14f, 1.0f);
			P.L(-0.82f, -0.80f, 0.82f, 0.80f, 0.6f);
		}
		// ---- Stage 5.8 light glyphs (Agent LIGHTS; vector fallback, no atlas cells)
		else if (Id == TEXT("block_lamp"))
		{
			// Ceiling lamp: suspension cord, trapezoid shade, glowing diffuser bar and three light rays.
			P.L(0.0f, -0.88f, 0.0f, -0.50f, 1.1f);
			P.ScanFill({ FVector2D(-0.30f, -0.50f), FVector2D(0.30f, -0.50f), FVector2D(0.62f, 0.06f), FVector2D(-0.62f, 0.06f) });
			P.FillRect(-0.46f, 0.12f, 0.46f, 0.30f);
			P.L(-0.34f, 0.48f, -0.52f, 0.78f, 1.0f);
			P.L(0.0f, 0.46f, 0.0f, 0.86f, 1.0f);
			P.L(0.34f, 0.48f, 0.52f, 0.78f, 1.0f);
		}
		else if (Id == TEXT("block_spotlight"))
		{
			// Floodlight: tapered housing with a bright lens line, mounting bracket below and three beam rays.
			P.Poly({ FVector2D(-0.60f, -0.30f), FVector2D(0.14f, -0.44f), FVector2D(0.36f, -0.38f), FVector2D(0.36f, 0.06f),
				FVector2D(0.36f, 0.38f), FVector2D(0.14f, 0.44f), FVector2D(-0.60f, 0.30f) }, false, 1.15f);
			P.L(0.24f, -0.40f, 0.24f, 0.40f, 1.35f);
			P.L(-0.30f, 0.44f, -0.30f, 0.66f, 0.95f);
			P.L(-0.64f, 0.66f, 0.04f, 0.66f, 0.95f);
			P.L(0.52f, -0.24f, 0.94f, -0.50f, 1.0f);
			P.L(0.52f, 0.0f, 0.98f, 0.0f, 1.0f);
			P.L(0.52f, 0.24f, 0.94f, 0.50f, 1.0f);
		}
		else if (Id == TEXT("flashlight"))
		{
			// Handheld flashlight: body, flared head with bright lens, switch and three beam rays.
			P.StrokeRect(-0.80f, -0.17f, -0.18f, 0.17f, 0.06f);
			P.ScanFill({ FVector2D(-0.16f, -0.17f), FVector2D(0.16f, -0.34f), FVector2D(0.16f, 0.34f), FVector2D(-0.16f, 0.17f) });
			P.FillRect(0.18f, -0.32f, 0.27f, 0.32f);
			P.FillRect(-0.52f, 0.20f, -0.32f, 0.28f);
			P.L(0.44f, -0.20f, 0.86f, -0.46f, 1.0f);
			P.L(0.44f, 0.0f, 0.92f, 0.0f, 1.0f);
			P.L(0.44f, 0.20f, 0.86f, 0.46f, 1.0f);
		}
		// ---- Stage 6.0 building + mech glyphs (Agent BLOCK-GEN; vector fallback, no atlas cells)
		else if (Id == TEXT("block_plate_wood"))
		{
			// Wood plate: upright plank panel with vertical board seams and grain ticks.
			P.StrokeRect(-0.62f, -0.78f, 0.62f, 0.78f, 0.10f);
			P.L(-0.21f, -0.78f, -0.21f, 0.78f, 0.75f);
			P.L(0.21f, -0.78f, 0.21f, 0.78f, 0.75f);
			P.L(-0.48f, 0.30f, -0.32f, 0.42f, 0.9f);
			P.L(0.32f, -0.36f, 0.48f, -0.24f, 0.9f);
			P.L(-0.02f, 0.12f, 0.14f, 0.24f, 0.9f);
		}
		else if (Id == TEXT("block_plate_stone"))
		{
			// Stone plate: masonry slab with staggered joints.
			P.StrokeRect(-0.62f, -0.78f, 0.62f, 0.78f, 0.10f);
			P.L(-0.62f, 0.0f, 0.62f, 0.0f, 0.8f);
			P.L(0.0f, -0.78f, 0.0f, 0.0f, 0.8f);
			P.L(-0.62f, -0.40f, -0.30f, -0.40f, 0.7f);
			P.L(-0.30f, 0.0f, -0.30f, 0.38f, 0.8f);
			P.L(0.30f, 0.0f, 0.30f, 0.38f, 0.8f);
			P.L(-0.62f, 0.38f, 0.62f, 0.38f, 0.8f);
			P.L(0.30f, 0.38f, 0.30f, 0.78f, 0.8f);
		}
		else if (Id == TEXT("block_plate_metal"))
		{
			// Metal plate: bevelled steel sheet with inner stiffener and corner rivets.
			P.StrokeRect(-0.62f, -0.78f, 0.62f, 0.78f, 0.10f);
			P.StrokeRect(-0.34f, -0.50f, 0.34f, 0.50f, 0.08f);
			P.Circ(-0.48f, -0.64f, 0.075f, true);
			P.Circ(0.48f, -0.64f, 0.075f, true);
			P.Circ(-0.48f, 0.64f, 0.075f, true);
			P.Circ(0.48f, 0.64f, 0.075f, true);
			P.L(-0.42f, -0.28f, -0.42f, 0.28f, 0.65f);
			P.L(0.42f, -0.28f, 0.42f, 0.28f, 0.65f);
		}
		else if (Id == TEXT("block_door_wood"))
		{
			// Wood door: framed plank door with rails and a handle.
			P.StrokeRect(-0.52f, -0.84f, 0.52f, 0.84f, 0.12f);
			P.L(-0.52f, 0.40f, 0.52f, 0.40f, 0.8f);
			P.L(-0.52f, -0.40f, 0.52f, -0.40f, 0.8f);
			P.L(-0.26f, -0.84f, -0.26f, 0.84f, 0.65f);
			P.L(0.0f, -0.84f, 0.0f, 0.84f, 0.65f);
			P.L(0.26f, -0.84f, 0.26f, 0.84f, 0.65f);
			P.Circ(0.36f, 0.02f, 0.085f, true);
		}
		else if (Id == TEXT("block_door_metal"))
		{
			// Metal door: reinforced steel leaf with inner panel, orange hazard band and a handle.
			P.StrokeRect(-0.52f, -0.84f, 0.52f, 0.84f, 0.13f);
			P.StrokeRect(-0.34f, -0.60f, 0.34f, 0.60f, 0.08f);
			P.ScanFill({ FVector2D(-0.34f, 0.20f), FVector2D(0.34f, 0.36f), FVector2D(0.34f, 0.52f), FVector2D(-0.34f, 0.36f) });
			P.Circ(0.30f, -0.08f, 0.08f, true);
			P.Circ(-0.44f, -0.70f, 0.05f, true);
			P.Circ(0.44f, -0.70f, 0.05f, true);
		}
		else if (Id == TEXT("block_garage_door"))
		{
			// Garage door: 3 sections wide, four horizontal sectional panels and side tracks.
			P.L(-0.86f, -0.72f, -0.86f, 0.72f, 1.1f);
			P.L(0.86f, -0.72f, 0.86f, 0.72f, 1.1f);
			P.L(-0.86f, 0.72f, 0.86f, 0.72f, 1.2f);
			P.StrokeRect(-0.66f, -0.72f, 0.66f, 0.66f, 0.10f);
			P.L(-0.66f, 0.32f, 0.66f, 0.32f, 0.8f);
			P.L(-0.66f, -0.02f, 0.66f, -0.02f, 0.8f);
			P.L(-0.66f, -0.36f, 0.66f, -0.36f, 0.8f);
			P.L(-0.22f, -0.72f, -0.22f, 0.66f, 0.55f);
			P.L(0.22f, -0.72f, 0.22f, 0.66f, 0.55f);
		}
		else if (Id == TEXT("block_window"))
		{
			// Window: framed glazed pane with cross mullions and reflection strokes.
			P.StrokeRect(-0.64f, -0.72f, 0.64f, 0.72f, 0.12f);
			P.L(0.0f, -0.72f, 0.0f, 0.72f, 0.8f);
			P.L(-0.64f, 0.0f, 0.64f, 0.0f, 0.8f);
			P.L(-0.46f, -0.50f, -0.18f, -0.14f, 0.9f);
			P.L(-0.46f, -0.22f, -0.18f, 0.14f, 0.9f);
			P.L(0.18f, -0.50f, 0.46f, -0.14f, 0.9f);
			P.L(-0.78f, -0.72f, 0.78f, -0.72f, 1.1f);
		}
		else if (Id == TEXT("block_rotor"))
		{
			// Rotor: stator ring with three spinning blades and a hub.
			P.Circ(0.0f, 0.0f, 0.80f, false);
			P.Circ(0.0f, 0.0f, 0.52f, false);
			P.L(0.0f, 0.0f, 0.0f, 0.70f, 1.3f);
			P.L(0.0f, 0.0f, 0.62f, -0.36f, 1.3f);
			P.L(0.0f, 0.0f, -0.62f, -0.36f, 1.3f);
			P.Circ(0.0f, 0.0f, 0.17f, true);
		}
		else if (Id == TEXT("block_piston"))
		{
			// Piston: cylinder housing, guide collar, extending rod with clevis eye and mounting lugs.
			P.StrokeRect(-0.84f, -0.30f, 0.10f, 0.30f, 0.11f);
			P.FillRect(-0.78f, -0.18f, -0.48f, 0.18f);
			P.FillRect(-0.34f, -0.40f, -0.10f, 0.40f);
			P.FillRect(0.10f, -0.11f, 0.70f, 0.11f);
			P.Circ(0.78f, 0.0f, 0.17f, false);
			P.Circ(0.78f, 0.0f, 0.05f, true);
			P.L(-0.84f, -0.44f, -0.84f, -0.30f, 1.1f);
			P.L(-0.84f, 0.44f, -0.84f, 0.30f, 1.1f);
			P.L(-0.66f, 0.40f, -0.54f, 0.58f, 1.0f);
			P.L(-0.54f, 0.58f, -0.30f, 0.58f, 1.0f);
		}
		else if (Id == TEXT("block_hinge"))
		{
			// Hinge: fixed bracket with pivot pin and a tilting head arm.
			P.StrokeRect(-0.84f, -0.62f, -0.22f, 0.62f, 0.11f);
			P.L(-0.84f, -0.30f, -0.22f, -0.30f, 0.75f);
			P.L(-0.84f, 0.30f, -0.22f, 0.30f, 0.75f);
			P.Circ(-0.22f, 0.0f, 0.22f, false);
			P.Circ(-0.22f, 0.0f, 0.09f, true);
			P.Poly({ FVector2D(-0.02f, -0.20f), FVector2D(0.80f, -0.62f), FVector2D(0.80f, 0.16f), FVector2D(-0.02f, 0.20f) }, false, 1.1f);
			P.Circ(0.62f, -0.26f, 0.07f, true);
			P.L(0.26f, 0.52f, 0.66f, 0.36f, 0.9f);
			P.L(0.66f, 0.36f, 0.78f, -0.02f, 0.9f);
		}
		else
		{
			// Unknown ids: neutral rounded square with a dot.
			P.StrokeRect(-0.70f, -0.70f, 0.70f, 0.70f, 0.22f);
			P.Circ(0.0f, 0.0f, 0.24f, true);
		}
	}

	// ============================================================================ procedural item icon atlas
	namespace
	{
		constexpr int32 GCell = 128;
		constexpr int32 GAtlasCols = 8;
		// Stage 5.2: 9 rows (72 cells) — rows 0..5 were the Stage 4/5 set, row 6 + 7 hold the 11 new component icons
		// ("comp_*"), the rest stays transparent.
		constexpr int32 GAtlasRows = 9;
		constexpr int32 GAtlasW = GCell * GAtlasCols;
		constexpr int32 GAtlasH = GCell * GAtlasRows;

		FORCEINLINE FLinearColor Mix(const FLinearColor& A, const FLinearColor& B, float T)
		{
			return FLinearColor(A.R + (B.R - A.R) * T, A.G + (B.G - A.G) * T, A.B + (B.B - A.B) * T, 1.0f);
		}

		FORCEINLINE float SdCircle(float X, float Y, float CX, float CY, float R)
		{
			return FMath::Sqrt((X - CX) * (X - CX) + (Y - CY) * (Y - CY)) - R;
		}

		FORCEINLINE float SdBox(float X, float Y, float CX, float CY, float HX, float HY)
		{
			const float DX = FMath::Abs(X - CX) - HX;
			const float DY = FMath::Abs(Y - CY) - HY;
			const float Ox = FMath::Max(DX, 0.0f);
			const float Oy = FMath::Max(DY, 0.0f);
			return FMath::Sqrt(Ox * Ox + Oy * Oy) + FMath::Min(FMath::Max(DX, DY), 0.0f);
		}

		FORCEINLINE float SdRoundBox(float X, float Y, float CX, float CY, float HX, float HY, float R)
		{
			return SdBox(X, Y, CX, CY, FMath::Max(0.0f, HX - R), FMath::Max(0.0f, HY - R)) - R;
		}

		FORCEINLINE float SdCapsule(float X, float Y, float AX, float AY, float BX, float BY, float R)
		{
			const float PX = X - AX;
			const float PY = Y - AY;
			const float VX = BX - AX;
			const float VY = BY - AY;
			const float Den = VX * VX + VY * VY;
			const float H = Den > 1e-5f ? FMath::Clamp((PX * VX + PY * VY) / Den, 0.0f, 1.0f) : 0.0f;
			const float QX = PX - VX * H;
			const float QY = PY - VY * H;
			return FMath::Sqrt(QX * QX + QY * QY) - R;
		}

		FORCEINLINE void Rotate(float& X, float& Y, float CX, float CY, float AngleDeg)
		{
			const float A = FMath::DegreesToRadians(AngleDeg);
			const float Cs = FMath::Cos(A);
			const float Sn = FMath::Sin(A);
			const float DX = X - CX;
			const float DY = Y - CY;
			X = CX + DX * Cs - DY * Sn;
			Y = CY + DX * Sn + DY * Cs;
		}

		/** Signed distance to a simple polygon (negative inside). */
		float SdPolygon(float X, float Y, const TArray<FVector2D>& V)
		{
			const int32 N = V.Num();
			if (N < 3)
			{
				return 1e6f;
			}
			float D = 1e20f;
			bool bInside = false;
			for (int32 i = 0, j = N - 1; i < N; j = i, ++i)
			{
				const float Vix = static_cast<float>(V[i].X);
				const float Viy = static_cast<float>(V[i].Y);
				const float Vjx = static_cast<float>(V[j].X);
				const float Vjy = static_cast<float>(V[j].Y);
				const float Ex = Vjx - Vix;
				const float Ey = Vjy - Viy;
				const float Wx = X - Vix;
				const float Wy = Y - Viy;
				const float Den = Ex * Ex + Ey * Ey;
				const float T = Den > 1e-6f ? FMath::Clamp((Wx * Ex + Wy * Ey) / Den, 0.0f, 1.0f) : 0.0f;
				const float Bx = Wx - Ex * T;
				const float By = Wy - Ey * T;
				D = FMath::Min(D, Bx * Bx + By * By);
				const bool bC1 = Y >= Viy;
				const bool bC2 = Y < Vjy;
				const bool bC3 = Ex * Wy > Ey * Wx;
				if ((bC1 && bC2 && bC3) || (!bC1 && !bC2 && !bC3))
				{
					bInside = !bInside;
				}
			}
			return (bInside ? -1.0f : 1.0f) * FMath::Sqrt(D);
		}

		FORCEINLINE TArray<FVector2D> Poly(std::initializer_list<FVector2D> Pts)
		{
			return TArray<FVector2D>(Pts);
		}

		/** Software SDF rasteriser for one 128x128 atlas cell (coordinates are cell pixels, origin top-left). */
		struct FCellRaster
		{
			TArray<float> Dist;
			TArray<FLinearColor> Col;

			void Begin()
			{
				Dist.Init(1e6f, GCell * GCell);
				Col.Init(FLinearColor::White, GCell * GCell);
			}

			template <typename TSdf>
			void Shape(TSdf&& Sdf, const FLinearColor& Top, const FLinearColor& Bottom)
			{
				for (int32 Y = 0; Y < GCell; ++Y)
				{
					const float Fy = static_cast<float>(Y) + 0.5f;
					const FLinearColor RowCol = Mix(Top, Bottom, static_cast<float>(Y) / static_cast<float>(GCell - 1));
					for (int32 X = 0; X < GCell; ++X)
					{
						const int32 I = Y * GCell + X;
						const float D = Sdf(static_cast<float>(X) + 0.5f, Fy);
						if (D < Dist[I])
						{
							Dist[I] = D;
							Col[I] = RowCol;
						}
					}
				}
			}

			void ShapeCircle(float CX, float CY, float R, const FLinearColor& Top, const FLinearColor& Bottom)
			{
				Shape([=](float X, float Y) { return SdCircle(X, Y, CX, CY, R); }, Top, Bottom);
			}

			void ShapeBox(float CX, float CY, float HX, float HY, float R, float AngleDeg, const FLinearColor& Top, const FLinearColor& Bottom)
			{
				Shape([=](float X, float Y) { if (AngleDeg != 0.0f) { Rotate(X, Y, CX, CY, -AngleDeg); } return SdRoundBox(X, Y, CX, CY, HX, HY, R); }, Top, Bottom);
			}

			void ShapeCapsule(float AX, float AY, float BX, float BY, float R, const FLinearColor& Top, const FLinearColor& Bottom)
			{
				Shape([=](float X, float Y) { return SdCapsule(X, Y, AX, AY, BX, BY, R); }, Top, Bottom);
			}

			void ShapePoly(const TArray<FVector2D>& V, const FLinearColor& Top, const FLinearColor& Bottom)
			{
				Shape([&V](float X, float Y) { return SdPolygon(X, Y, V); }, Top, Bottom);
			}

			/** Ring / line drawn on top of existing shapes (torus SDF). */
			void Ring(float CX, float CY, float R, float HalfWidth, const FLinearColor& C)
			{
				Shape([=](float X, float Y) { return FMath::Abs(SdCircle(X, Y, CX, CY, R)) - HalfWidth; }, C, C);
			}

			void Line(float AX, float AY, float BX, float BY, float R, const FLinearColor& C)
			{
				Shape([=](float X, float Y) { return SdCapsule(X, Y, AX, AY, BX, BY, R); }, C, C);
			}
		};

		// Authoring palette (sRGB values kept as plain 0..1 FLinearColor containers).
		const FLinearColor CWoodL(0.76f, 0.56f, 0.34f), CWoodM(0.62f, 0.43f, 0.25f), CWoodD(0.42f, 0.28f, 0.16f);
		const FLinearColor CPlankL(0.86f, 0.69f, 0.45f), CPlankD(0.70f, 0.52f, 0.31f);
		const FLinearColor CStoneL(0.62f, 0.65f, 0.70f), CStoneM(0.47f, 0.50f, 0.56f), CStoneD(0.32f, 0.35f, 0.40f);
		const FLinearColor CSteelL(0.84f, 0.87f, 0.92f), CSteelM(0.62f, 0.66f, 0.73f), CSteelD(0.38f, 0.41f, 0.48f);
		const FLinearColor CCopperL(0.95f, 0.62f, 0.36f), CCopperD(0.72f, 0.38f, 0.17f);
		const FLinearColor CGoldL(1.0f, 0.86f, 0.36f), CGoldD(0.86f, 0.62f, 0.12f);
		const FLinearColor CSoilL(0.55f, 0.39f, 0.25f), CSoilD(0.36f, 0.24f, 0.14f);
		const FLinearColor CSandL(0.92f, 0.80f, 0.55f), CSandD(0.78f, 0.64f, 0.40f);
		const FLinearColor CFiberL(0.50f, 0.82f, 0.38f), CFiberD(0.26f, 0.55f, 0.26f);
		const FLinearColor CGreenGemL(0.62f, 1.0f, 0.78f), CGreenGemM(0.28f, 0.86f, 0.55f), CGreenGemD(0.12f, 0.60f, 0.42f);
		const FLinearColor CBlueGemL(0.62f, 0.84f, 1.0f), CBlueGemM(0.30f, 0.56f, 0.95f), CBlueGemD(0.14f, 0.34f, 0.72f);
		const FLinearColor CCharcoal(0.34f, 0.36f, 0.42f), CCharcoalD(0.22f, 0.24f, 0.29f);

		void DrawRockBlob(FCellRaster& R, const FLinearColor& Top, const FLinearColor& Bottom, float Seed, float CX, float CY, float Scale, int32 Variant)
		{
			TArray<FVector2D> Blob;
			Blob.Reserve(10);
			const int32 N = 9;
			for (int32 i = 0; i < N; ++i)
			{
				const float A = 2.0f * PI * static_cast<float>(i) / static_cast<float>(N) + 0.3f * Seed;
				const float Rad = Scale * (0.86f + 0.16f * FMath::Sin(A * 3.0f + Seed * 2.3f) + 0.08f * FMath::Sin(A * 5.0f + Seed));
				float Px = CX + FMath::Cos(A) * Rad * 1.10f;
				float Py = CY + FMath::Sin(A) * Rad * 0.88f;
				// Flatten the bottom.
				if (Py > CY + Scale * 0.62f)
				{
					Py = CY + Scale * 0.62f;
				}
				Blob.Add(FVector2D(Px, Py));
			}
			// Variant offset: slide the polygon so it is defined in local 0..128 cell coordinates.
			R.ShapePoly(Blob, Top, Bottom);

			// Top-left lit facet.
			TArray<FVector2D> Facet;
			Facet.Add(FVector2D(CX - Scale * 0.52f, CY - Scale * 0.10f));
			Facet.Add(FVector2D(CX - Scale * 0.26f, CY - Scale * 0.52f));
			Facet.Add(FVector2D(CX + Scale * 0.16f, CY - Scale * 0.50f));
			Facet.Add(FVector2D(CX - Scale * 0.02f, CY - Scale * 0.12f));
			Facet.Add(FVector2D(CX - Scale * 0.30f, CY + Scale * 0.08f));
			R.ShapePoly(Facet, Mix(Top, FLinearColor::White, 0.22f), Mix(Top, Bottom, 0.35f));
			(void)Variant;
		}

		void DrawOreCell(FCellRaster& R, const FLinearColor& OreL, const FLinearColor& OreD, float Seed, int32 Specks, float SpeckR)
		{
			DrawRockBlob(R, CStoneL, CStoneD, Seed, 66.0f, 72.0f, 36.0f, 0);
			// mineral speckles (diamond-ish facets)
			const float Sx[5] = { -18.0f, 14.0f, -2.0f, 22.0f, -24.0f };
			const float Sy[5] = { -10.0f, -14.0f, 16.0f, 12.0f, 14.0f };
			for (int32 i = 0; i < Specks && i < 5; ++i)
			{
				const float Px = 66.0f + Sx[i] * 1.15f + FMath::Sin(Seed + i * 1.7f) * 5.0f;
				const float Py = 70.0f + Sy[i] + FMath::Cos(Seed * 1.3f + i) * 3.0f;
				TArray<FVector2D> D;
				D.Add(FVector2D(Px - SpeckR, Py));
				D.Add(FVector2D(Px - SpeckR * 0.25f, Py - SpeckR));
				D.Add(FVector2D(Px + SpeckR, Py - SpeckR * 0.35f));
				D.Add(FVector2D(Px + SpeckR * 0.75f, Py + SpeckR * 0.8f));
				D.Add(FVector2D(Px - SpeckR * 0.4f, Py + SpeckR));
				R.ShapePoly(D, OreL, OreD);
			}
		}

		void DrawGemCell(FCellRaster& R, const FLinearColor& L, const FLinearColor& M, const FLinearColor& D)
		{
			const TArray<FVector2D> Body = Poly({ FVector2D(64, 16), FVector2D(98, 48), FVector2D(86, 106), FVector2D(46, 110), FVector2D(30, 50) });
			R.ShapePoly(Body, M, D);
			R.ShapePoly(Poly({ FVector2D(64, 16), FVector2D(64, 48), FVector2D(30, 50) }), L, M);
			R.ShapePoly(Poly({ FVector2D(64, 16), FVector2D(98, 48), FVector2D(64, 48) }), M, L);
			R.ShapePoly(Poly({ FVector2D(64, 48), FVector2D(98, 48), FVector2D(86, 106), FVector2D(46, 110), FVector2D(30, 50) }), Mix(M, D, 0.35f), D);
			R.ShapePoly(Poly({ FVector2D(64, 48), FVector2D(30, 50), FVector2D(46, 110) }), M, Mix(M, D, 0.6f));
			R.Line(60.0f, 34.0f, 50.0f, 66.0f, 2.4f, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f) * 1.0f);
			R.Line(53.0f, 70.0f, 50.0f, 86.0f, 1.8f, Mix(L, FLinearColor::White, 0.4f));
		}

		void DrawCubeCell(FCellRaster& R, bool bWood)
		{
			const TArray<FVector2D> Top = Poly({ FVector2D(64, 22), FVector2D(110, 44), FVector2D(64, 66), FVector2D(18, 44) });
			const TArray<FVector2D> Left = Poly({ FVector2D(18, 44), FVector2D(64, 66), FVector2D(64, 112), FVector2D(18, 90) });
			const TArray<FVector2D> Right = Poly({ FVector2D(64, 66), FVector2D(110, 44), FVector2D(110, 90), FVector2D(64, 112) });
			if (bWood)
			{
				R.ShapePoly(Top, CPlankL, CPlankD);
				R.ShapePoly(Left, CWoodM, CWoodD);
				R.ShapePoly(Right, Mix(CWoodM, CWoodD, 0.55f), CWoodD);
				// plank seams
				R.Line(41.0f, 33.0f, 87.0f, 55.0f, 1.3f, CWoodD);
				R.Line(41.0f, 67.0f, 41.0f, 100.0f, 1.3f, CWoodD);
				R.Line(87.0f, 67.0f, 87.0f, 100.0f, 1.3f, CWoodD);
			}
			else
			{
				R.ShapePoly(Top, CStoneL, CStoneM);
				R.ShapePoly(Left, CStoneM, CStoneD);
				R.ShapePoly(Right, Mix(CStoneM, CStoneD, 0.6f), CStoneD);
				// brick seams
				R.Line(30.0f, 66.0f, 52.0f, 77.0f, 1.3f, CStoneD);
				R.Line(41.0f, 55.0f, 41.0f, 78.0f, 1.3f, CStoneD);
				R.Line(76.0f, 66.0f, 98.0f, 55.0f, 1.3f, CStoneD);
				R.Line(87.0f, 56.0f, 87.0f, 89.0f, 1.3f, CStoneD);
				R.Line(64.0f, 30.0f, 88.0f, 41.0f, 1.2f, CStoneM);
			}
		}

		void DrawLogCell(FCellRaster& R)
		{
			R.ShapeCapsule(34.0f, 66.0f, 96.0f, 62.0f, 22.0f, CWoodL, CWoodM);
			R.ShapeCapsule(60.0f, 72.0f, 100.0f, 68.0f, 4.0f, CWoodD, CWoodD);
			R.ShapeCircle(34.0f, 66.0f, 22.0f, CPlankL, CPlankD);
			R.Ring(34.0f, 66.0f, 14.0f, 1.6f, CWoodM);
			R.Ring(34.0f, 66.0f, 7.0f, 1.4f, CWoodM);
		}

		void DrawIngotCell(FCellRaster& R, const FLinearColor& L, const FLinearColor& D)
		{
			R.ShapePoly(Poly({ FVector2D(20, 94), FVector2D(40, 58), FVector2D(86, 58), FVector2D(108, 94) }), Mix(L, D, 0.25f), D);
			R.ShapePoly(Poly({ FVector2D(40, 58), FVector2D(52, 42), FVector2D(98, 42), FVector2D(86, 58) }), L, Mix(L, D, 0.25f));
			R.ShapePoly(Poly({ FVector2D(20, 94), FVector2D(108, 94), FVector2D(102, 102), FVector2D(26, 102) }), D, Mix(D, FLinearColor::Black, 0.25f));
			R.Line(46.0f, 66.0f, 84.0f, 66.0f, 2.2f, Mix(L, FLinearColor::White, 0.35f));
		}

		void DrawPickaxeCell(FCellRaster& R)
		{
			R.ShapeCapsule(28.0f, 104.0f, 90.0f, 34.0f, 7.0f, CPlankL, CWoodM);
			// Curved steel head.
			R.ShapePoly(Poly({ FVector2D(24, 50), FVector2D(34, 30), FVector2D(58, 16), FVector2D(88, 14), FVector2D(108, 26), FVector2D(106, 40), FVector2D(84, 30), FVector2D(60, 30), FVector2D(42, 42), FVector2D(34, 58) }), CSteelL, CSteelD);
			R.Line(40.0f, 32.0f, 62.0f, 21.0f, 2.0f, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f));
		}

		void DrawAxeCell(FCellRaster& R)
		{
			R.ShapeCapsule(26.0f, 106.0f, 86.0f, 38.0f, 7.0f, CPlankL, CWoodM);
			R.ShapePoly(Poly({ FVector2D(72, 24), FVector2D(98, 12), FVector2D(116, 36), FVector2D(112, 64), FVector2D(92, 74), FVector2D(76, 50) }), CSteelL, CSteelD);
			R.Line(100.0f, 18.0f, 113.0f, 42.0f, 2.4f, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f));
			R.ShapeBox(82.0f, 40.0f, 8.0f, 10.0f, 3.0f, -40.0f, CWoodD, CWoodD);
		}

		void DrawHammerCell(FCellRaster& R, bool bWoodHead)
		{
			R.ShapeCapsule(28.0f, 104.0f, 82.0f, 44.0f, 6.5f, CPlankL, CWoodM);
			if (bWoodHead)
			{
				R.ShapeBox(88.0f, 36.0f, 27.0f, 13.0f, 5.0f, -42.0f, CPlankL, CWoodD);
				R.Line(72.0f, 24.0f, 104.0f, 48.0f, 1.4f, CWoodD);
			}
			else
			{
				R.ShapeBox(88.0f, 36.0f, 27.0f, 12.0f, 4.0f, -42.0f, CSteelL, CSteelD);
				R.Line(70.0f, 22.0f, 98.0f, 44.0f, 1.6f, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f));
			}
			R.ShapeCapsule(74.0f, 40.0f, 92.0f, 36.0f, 4.0f, CWoodD, CWoodD);
		}

		// ---- Stage 5.1 drill tool cells (tier 1..4): distinct silhouettes + tier accent colours
		//   Tier 0 "tool_drill_1" Pulse Borer   — compact hand borer with tapered bit + pulse ring (orange)
		//   Tier 1 "tool_drill_2" Wide Bore     — wide body, fore-grip, flared cutter head          (cyan)
		//   Tier 2 "tool_drill_3" Tunnel Cutter — top handle, twin prongs + centre tooth           (yellow)
		//   Tier 3 "tool_drill_4" Directional   — rear fins, elongated body, long probe            (violet)
		void DrawDrillCell(FCellRaster& R, int32 Tier)
		{
			const FLinearColor CGripL(0.32f, 0.34f, 0.40f, 1.0f), CGripD(0.14f, 0.15f, 0.19f, 1.0f);
			const FLinearColor CSteelHi(0.95f, 0.97f, 1.0f, 1.0f);
			FLinearColor AccL, AccD;
			switch (Tier)
			{
			case 1:  AccL = FLinearColor(0.56f, 0.90f, 1.0f, 1.0f); AccD = FLinearColor(0.14f, 0.56f, 0.86f, 1.0f); break; // cyan
			case 2:  AccL = FLinearColor(1.0f, 0.92f, 0.42f, 1.0f); AccD = FLinearColor(0.86f, 0.62f, 0.10f, 1.0f); break; // yellow
			case 3:  AccL = FLinearColor(0.88f, 0.66f, 1.0f, 1.0f); AccD = FLinearColor(0.50f, 0.22f, 0.84f, 1.0f); break; // violet
			case 0:
			default: AccL = FLinearColor(1.0f, 0.62f, 0.25f, 1.0f); AccD = FLinearColor(0.90f, 0.38f, 0.06f, 1.0f); break; // orange
			}

			if (Tier == 0)
			{
				// Pulse Borer: compact pistol-style borer pointing right.
				R.ShapeCapsule(46.0f, 76.0f, 38.0f, 108.0f, 10.0f, CGripL, CGripD);
				R.ShapeBox(42.0f, 94.0f, 11.0f, 4.0f, 2.0f, 15.0f, AccL, AccD);
				R.ShapeBox(25.0f, 60.0f, 5.0f, 12.0f, 3.0f, 0.0f, CSteelM, CSteelD);
				R.ShapeBox(54.0f, 60.0f, 28.0f, 17.0f, 7.0f, 0.0f, CSteelL, CSteelM);
				R.ShapeBox(54.0f, 68.0f, 26.0f, 8.0f, 4.0f, 0.0f, CSteelM, CSteelD);
				R.ShapeBox(52.0f, 60.0f, 6.0f, 17.0f, 3.0f, 0.0f, AccL, AccD);
				R.Line(66.0f, 53.0f, 79.0f, 53.0f, 1.8f, CSteelD);
				R.Line(66.0f, 61.0f, 75.0f, 61.0f, 1.8f, CSteelD);
				// chuck + tapered bit + pulse ring
				R.ShapePoly(Poly({ FVector2D(82, 48), FVector2D(94, 53), FVector2D(94, 67), FVector2D(82, 72) }), CSteelM, CSteelD);
				R.ShapePoly(Poly({ FVector2D(94, 56), FVector2D(120, 64), FVector2D(94, 72) }), CSteelHi, CSteelD);
				R.Line(96.0f, 64.0f, 116.0f, 64.0f, 1.6f, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f));
				R.Ring(103.0f, 64.0f, 10.0f, 1.8f, AccL);
			}
			else if (Tier == 1)
			{
				// Wide Bore: wider body, fore-grip, cyan collar + flared cutter head.
				R.ShapeCapsule(44.0f, 76.0f, 36.0f, 108.0f, 10.0f, CGripL, CGripD);
				R.ShapeCapsule(74.0f, 82.0f, 78.0f, 104.0f, 8.0f, CGripL, CGripD);
				R.ShapeBox(76.0f, 94.0f, 8.0f, 3.0f, 1.5f, -4.0f, AccL, AccD);
				R.ShapeBox(22.0f, 58.0f, 5.0f, 13.0f, 3.0f, 0.0f, CSteelM, CSteelD);
				R.ShapeBox(50.0f, 58.0f, 30.0f, 19.0f, 8.0f, 0.0f, CSteelL, CSteelM);
				R.ShapeBox(50.0f, 69.0f, 28.0f, 8.0f, 4.0f, 0.0f, CSteelM, CSteelD);
				R.ShapeBox(50.0f, 44.0f, 22.0f, 5.0f, 2.5f, 0.0f, AccL, AccD);
				R.ShapeBox(48.0f, 58.0f, 8.0f, 19.0f, 4.0f, 0.0f, AccL, AccD);
				R.Line(64.0f, 54.0f, 78.0f, 54.0f, 1.8f, CSteelD);
				R.Line(64.0f, 62.0f, 74.0f, 62.0f, 1.8f, CSteelD);
				// collar + flared wide-bore head
				R.ShapeBox(88.0f, 58.0f, 6.0f, 24.0f, 4.0f, 0.0f, AccL, AccD);
				R.ShapePoly(Poly({ FVector2D(94, 48), FVector2D(121, 34), FVector2D(121, 82), FVector2D(94, 68) }), CSteelHi, CSteelD);
				R.Line(97.0f, 55.0f, 117.0f, 45.0f, 1.8f, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f));
				R.Ring(104.0f, 58.0f, 8.0f, 1.8f, AccL);
			}
			else if (Tier == 2)
			{
				// Tunnel Cutter: heavy body, top handle, yellow hazard bars, twin prongs + centre tooth.
				R.ShapeCapsule(40.0f, 80.0f, 34.0f, 110.0f, 10.0f, CGripL, CGripD);
				// top handle
				R.ShapeCapsule(38.0f, 46.0f, 38.0f, 64.0f, 5.0f, CSteelM, CSteelD);
				R.ShapeCapsule(70.0f, 46.0f, 70.0f, 64.0f, 5.0f, CSteelM, CSteelD);
				R.ShapeBox(54.0f, 40.0f, 25.0f, 6.0f, 3.0f, 0.0f, CSteelL, CSteelM);
				R.ShapeBox(54.0f, 40.0f, 12.0f, 6.0f, 3.0f, 0.0f, AccL, AccD);
				// rear exhaust + body
				R.ShapeBox(20.0f, 64.0f, 6.0f, 14.0f, 3.0f, 0.0f, CSteelM, CSteelD);
				R.ShapeBox(20.0f, 64.0f, 3.0f, 9.0f, 1.5f, 0.0f, AccL, AccD);
				R.ShapeBox(54.0f, 64.0f, 30.0f, 21.0f, 8.0f, 0.0f, CSteelL, CSteelM);
				R.ShapeBox(54.0f, 76.0f, 28.0f, 8.0f, 4.0f, 0.0f, CSteelM, CSteelD);
				// hazard bars
				R.ShapeBox(44.0f, 62.0f, 5.0f, 17.0f, 2.0f, 12.0f, AccL, AccD);
				R.ShapeBox(64.0f, 62.0f, 5.0f, 17.0f, 2.0f, 12.0f, AccL, AccD);
				// cutter head plate + twin prongs + centre tooth
				R.ShapeBox(88.0f, 64.0f, 6.0f, 27.0f, 4.0f, 0.0f, CSteelM, CSteelD);
				R.ShapePoly(Poly({ FVector2D(94, 42), FVector2D(123, 51), FVector2D(94, 58) }), CSteelHi, CSteelM);
				R.ShapePoly(Poly({ FVector2D(94, 70), FVector2D(123, 77), FVector2D(94, 86) }), CSteelM, CSteelD);
				R.ShapePoly(Poly({ FVector2D(94, 58), FVector2D(115, 64), FVector2D(94, 70) }), AccL, AccD);
			}
			else
			{
				// Directional Drill: rear fins, elongated body with violet core, long probe.
				R.ShapeCapsule(46.0f, 76.0f, 40.0f, 108.0f, 9.0f, CGripL, CGripD);
				R.ShapeBox(42.0f, 92.0f, 9.0f, 3.5f, 1.5f, 15.0f, AccL, AccD);
				// rear fins + thruster
				R.ShapePoly(Poly({ FVector2D(14, 42), FVector2D(38, 52), FVector2D(38, 58), FVector2D(14, 58) }), CSteelM, CSteelD);
				R.ShapePoly(Poly({ FVector2D(14, 86), FVector2D(38, 76), FVector2D(38, 70), FVector2D(14, 70) }), CSteelM, CSteelD);
				R.ShapeBox(20.0f, 64.0f, 8.0f, 12.0f, 4.0f, 0.0f, CSteelM, CSteelD);
				R.ShapeBox(20.0f, 64.0f, 4.0f, 8.0f, 2.0f, 0.0f, AccL, AccD);
				// elongated body
				R.ShapeBox(54.0f, 64.0f, 28.0f, 15.0f, 7.0f, 0.0f, CSteelHi, CSteelM);
				R.ShapeBox(54.0f, 73.0f, 26.0f, 6.0f, 3.0f, 0.0f, CSteelM, CSteelD);
				R.ShapeBox(54.0f, 64.0f, 14.0f, 6.0f, 3.0f, 0.0f, AccL, AccD);
				R.ShapeCircle(34.0f, 64.0f, 4.0f, AccL, AccD);
				// chuck + long directional probe
				R.ShapeBox(84.0f, 64.0f, 5.0f, 10.0f, 2.0f, 0.0f, CSteelM, CSteelD);
				R.ShapePoly(Poly({ FVector2D(88, 57), FVector2D(124, 64), FVector2D(88, 71) }), CSteelHi, CSteelD);
				R.Line(90.0f, 64.0f, 118.0f, 64.0f, 1.6f, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f));
				R.Ring(96.0f, 64.0f, 9.0f, 1.6f, AccL);
				// directional chevrons above/below the probe
				R.Line(96.0f, 40.0f, 104.0f, 46.0f, 1.8f, AccL);
				R.Line(104.0f, 46.0f, 96.0f, 52.0f, 1.8f, AccL);
				R.Line(96.0f, 76.0f, 104.0f, 82.0f, 1.8f, AccL);
				R.Line(104.0f, 82.0f, 96.0f, 88.0f, 1.8f, AccL);
			}
		}

		// ---- Stage 5 component cells (ingots, steel plate, gear, wire, circuit, motor)
		void DrawSteelPlateCell(FCellRaster& R)
		{
			const FLinearColor L(0.86f, 0.89f, 0.94f), M(0.60f, 0.64f, 0.72f), D(0.34f, 0.37f, 0.44f);
			R.ShapeBox(64.0f, 70.0f, 46.0f, 34.0f, 8.0f, -8.0f, M, D);
			R.ShapeBox(64.0f, 60.0f, 46.0f, 34.0f, 8.0f, -8.0f, L, M);
			R.Line(30.0f, 54.0f, 94.0f, 46.0f, 2.2f, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f));
			for (int32 i = 0; i < 4; ++i)
			{
				const float X = (i % 2 == 0) ? 34.0f : 94.0f;
				const float Y = (i < 2) ? 46.0f : 76.0f;
				R.ShapeCircle(X, Y - (X - 64.0f) * 0.14f, 4.2f, D, D);
				R.ShapeCircle(X - 1.0f, Y - (X - 64.0f) * 0.14f - 1.0f, 1.8f, Mix(L, FLinearColor::White, 0.5f), L);
			}
		}

		void DrawGearCell(FCellRaster& R)
		{
			const FLinearColor L(0.88f, 0.90f, 0.94f), M(0.62f, 0.66f, 0.74f), D(0.36f, 0.40f, 0.48f);
			for (int32 i = 0; i < 8; ++i)
			{
				const float A = 45.0f * static_cast<float>(i);
				const float Rad = FMath::DegreesToRadians(A);
				R.ShapeBox(64.0f + FMath::Cos(Rad) * 38.0f, 64.0f + FMath::Sin(Rad) * 38.0f, 9.0f, 12.0f, 3.0f, A + 90.0f, L, D);
			}
			R.ShapeCircle(64.0f, 64.0f, 32.0f, L, M);
			R.ShapeCircle(64.0f, 64.0f, 22.0f, Mix(M, D, 0.5f), D);
			R.ShapeCircle(64.0f, 64.0f, 13.0f, FLinearColor(0.20f, 0.23f, 0.28f), FLinearColor(0.11f, 0.13f, 0.17f));
			R.Ring(64.0f, 64.0f, 27.0f, 1.8f, D);
		}

		void DrawWireCell(FCellRaster& R)
		{
			const FLinearColor L(0.99f, 0.68f, 0.38f), D(0.78f, 0.42f, 0.19f);
			R.Line(30.0f, 64.0f, 14.0f, 86.0f, 5.0f, D);
			R.Line(98.0f, 64.0f, 114.0f, 42.0f, 5.0f, L);
			for (int32 i = 2; i >= 0; --i)
			{
				const float X = 46.0f + 18.0f * static_cast<float>(i);
				R.ShapeCircle(X, 64.0f, 24.0f, FLinearColor(0.30f, 0.33f, 0.40f), FLinearColor(0.18f, 0.20f, 0.26f));
				R.Ring(X, 64.0f, 23.0f, 6.5f, (i == 1) ? L : D);
			}
			R.Ring(64.0f, 64.0f, 23.0f, 2.0f, Mix(L, FLinearColor::White, 0.4f));
		}

		void DrawCircuitCell(FCellRaster& R)
		{
			const FLinearColor BL(0.18f, 0.62f, 0.36f), BD(0.08f, 0.36f, 0.20f);
			const FLinearColor Gold(0.95f, 0.80f, 0.36f), Dark(0.62f, 0.50f, 0.20f);
			R.ShapeBox(64.0f, 64.0f, 48.0f, 42.0f, 7.0f, 0.0f, BL, BD);
			R.Line(24.0f, 36.0f, 44.0f, 36.0f, 2.2f, Gold);
			R.Line(44.0f, 36.0f, 52.0f, 28.0f, 2.2f, Gold);
			R.Line(24.0f, 92.0f, 40.0f, 92.0f, 2.2f, Gold);
			R.Line(40.0f, 92.0f, 50.0f, 100.0f, 2.2f, Dark);
			R.Line(84.0f, 36.0f, 104.0f, 36.0f, 2.2f, Gold);
			R.Line(84.0f, 94.0f, 104.0f, 94.0f, 2.2f, Gold);
			for (int32 i = 0; i < 4; ++i)
			{
				const float O = -10.0f + 6.6f * static_cast<float>(i);
				R.Line(64.0f + O, 43.0f, 64.0f + O, 49.0f, 1.8f, Gold);
				R.Line(64.0f + O, 79.0f, 64.0f + O, 85.0f, 1.8f, Gold);
				R.Line(43.0f, 64.0f + O, 49.0f, 64.0f + O, 1.8f, Gold);
				R.Line(79.0f, 64.0f + O, 85.0f, 64.0f + O, 1.8f, Gold);
			}
			R.ShapeBox(64.0f, 64.0f, 16.0f, 16.0f, 3.0f, 0.0f, FLinearColor(0.15f, 0.17f, 0.21f), FLinearColor(0.06f, 0.07f, 0.09f));
			R.ShapeCircle(64.0f, 60.0f, 3.2f, FLinearColor(0.35f, 0.95f, 0.55f), FLinearColor(0.35f, 0.95f, 0.55f));
			R.ShapeCircle(34.0f, 28.0f, 4.2f, Gold, Dark);
			R.ShapeCircle(96.0f, 100.0f, 4.2f, Gold, Dark);
			R.ShapeCircle(30.0f, 100.0f, 3.6f, Gold, Dark);
		}

		void DrawMotorCell(FCellRaster& R)
		{
			const FLinearColor L(0.76f, 0.80f, 0.86f), M(0.50f, 0.54f, 0.62f), D(0.24f, 0.27f, 0.33f);
			const FLinearColor CuL(0.95f, 0.62f, 0.36f), CuD(0.72f, 0.38f, 0.17f);
			R.ShapeBox(26.0f, 64.0f, 10.0f, 8.0f, 3.0f, 0.0f, L, M);
			R.ShapeBox(74.0f, 64.0f, 36.0f, 28.0f, 10.0f, 0.0f, L, D);
			for (int32 i = 0; i < 3; ++i)
			{
				R.Line(52.0f + 17.0f * static_cast<float>(i), 38.0f, 52.0f + 17.0f * static_cast<float>(i), 90.0f, 2.2f, D);
			}
			R.ShapeBox(108.0f, 64.0f, 9.0f, 22.0f, 5.0f, 0.0f, M, D);
			R.ShapeBox(80.0f, 30.0f, 6.0f, 9.0f, 2.0f, 0.0f, CuL, CuD);
			R.ShapeBox(98.0f, 30.0f, 6.0f, 9.0f, 2.0f, 0.0f, CuL, CuD);
			R.Line(48.0f, 48.0f, 96.0f, 48.0f, 2.2f, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f));
			R.ShapeCircle(64.0f, 64.0f, 9.0f, M, M);
			R.ShapeCircle(64.0f, 64.0f, 4.0f, D, D);
		}

		// ------------------------------------------------------------------ Stage 5.2 component icons (comp_*)
		// 128x128 SDF cells with their own palette (the DrawItemIcon atlas path ignores the registry tint for comp_* / tool_drill_*).
		void DrawMetalPipeCell(FCellRaster& R)
		{
			const FLinearColor L(0.82f, 0.86f, 0.92f), M(0.54f, 0.58f, 0.66f), D(0.28f, 0.31f, 0.38f);
			// diagonal pipe body (bottom-left -> top-right)
			R.ShapeCapsule(28.0f, 100.0f, 98.0f, 30.0f, 16.0f, M, D);
			R.Line(26.0f, 98.0f, 94.0f, 30.0f, 11.0f, M);
			R.Line(26.0f, 94.0f, 88.0f, 32.0f, 3.4f, L); // specular highlight
			// end flanges (perpendicular to the pipe axis, -45 deg)
			R.ShapeBox(28.0f, 98.0f, 25.0f, 7.0f, 3.0f, 45.0f, L, M);
			R.ShapeBox(96.0f, 32.0f, 25.0f, 7.0f, 3.0f, 45.0f, L, M);
			// dark bore + rim on the upper-right end
			R.ShapeCircle(100.0f, 28.0f, 12.0f, FLinearColor(0.16f, 0.18f, 0.22f), FLinearColor(0.07f, 0.08f, 0.11f));
			R.Ring(100.0f, 28.0f, 12.0f, 2.6f, L);
			// weld seam in the middle
			R.Line(58.0f, 76.0f, 76.0f, 58.0f, 2.2f, D);
		}

		void DrawMetalGridCell(FCellRaster& R)
		{
			// Grating: thin inner bars on the dark tile + thick frame bars (deeper SDF → cover the bar ends). No filled backing,
			// so the tile shows through the openings as "holes".
			const FLinearColor L(0.88f, 0.91f, 0.95f), M(0.60f, 0.64f, 0.72f), D(0.36f, 0.39f, 0.46f);
			const float Ang = -8.0f;
			const float A = FMath::DegreesToRadians(Ang);
			const float Ca = FMath::Cos(A), Sa = FMath::Sin(A);
			auto P = [Ca, Sa](float lx, float ly) { return FVector2D(64.0f + lx * Ca - ly * Sa, 64.0f + lx * Sa + ly * Ca); };
			for (int32 i = -1; i <= 1; ++i)
			{
				const float O = 15.0f * static_cast<float>(i);
				const FVector2D A0 = P(O, -42.0f), A1 = P(O, 42.0f);
				R.ShapeCapsule(A0.X, A0.Y, A1.X, A1.Y, 3.6f, M, D);
				const FVector2D B0 = P(-42.0f, O), B1 = P(42.0f, O);
				R.ShapeCapsule(B0.X, B0.Y, B1.X, B1.Y, 3.6f, M, D);
			}
			for (int32 Side = -1; Side <= 1; Side += 2)
			{
				const FVector2D T0 = P(-46.0f, 46.0f * Side), T1 = P(46.0f, 46.0f * Side);
				R.ShapeCapsule(T0.X, T0.Y, T1.X, T1.Y, 6.2f, L, M);
				const FVector2D S0 = P(46.0f * Side, -46.0f), S1 = P(46.0f * Side, 46.0f);
				R.ShapeCapsule(S0.X, S0.Y, S1.X, S1.Y, 6.2f, L, M);
			}
			// corner rivets (small dots slightly outside the frame corners)
			for (int32 Sx = -1; Sx <= 1; Sx += 2)
			{
				for (int32 Sy = -1; Sy <= 1; Sy += 2)
				{
					const FVector2D C = P(46.0f * Sx, 46.0f * Sy);
					R.ShapeCircle(C.X, C.Y, 5.2f, L, D);
				}
			}
		}

		void DrawCopperCoilCell(FCellRaster& R)
		{
			// Spring-like winding: stacked oval ring bands on the tile (the tile shows through the loops) + two lead wires.
			const FLinearColor L(0.99f, 0.72f, 0.42f), M(0.90f, 0.50f, 0.24f), D(0.60f, 0.29f, 0.11f);
			R.ShapeCapsule(56.0f, 104.0f, 22.0f, 114.0f, 4.6f, M, D);
			R.ShapeCapsule(70.0f, 104.0f, 104.0f, 114.0f, 4.6f, L, M);
			for (int32 i = 0; i < 5; ++i)
			{
				const float Y = 102.0f - 14.0f * static_cast<float>(i);
				const float Cx = 64.0f + ((i % 2 == 0) ? -3.0f : 3.0f);
				R.Shape([=](float X, float YY)
				{
					const float Dx = (X - Cx) / 34.0f;
					const float Dy = (YY - Y) / 17.0f;
					const float K = FMath::Sqrt(Dx * Dx + Dy * Dy);
					return FMath::Abs(K - 1.0f) * 17.0f - 6.0f;
				}, (i >= 3) ? L : M, (i >= 3) ? M : D);
			}
			// bright highlight along the top loop
			R.Shape([](float X, float Y)
			{
				const float Dx = (X - 67.0f) / 34.0f;
				const float Dy = (Y - 46.0f) / 17.0f;
				const float K = FMath::Sqrt(Dx * Dx + Dy * Dy);
				return FMath::Abs(K - 1.0f) * 17.0f - 2.6f;
			}, FLinearColor(1.0f, 0.90f, 0.74f), L);
		}

		void DrawBearingCell(FCellRaster& R)
		{
			// Ball bearing: outer race ring, dark cage ring, bright balls, inner race ring; the bore stays the dark tile.
			const FLinearColor L(0.94f, 0.96f, 0.99f), M(0.66f, 0.70f, 0.78f), D(0.36f, 0.39f, 0.46f);
			R.Shape([](float X, float Y) { return FMath::Abs(SdCircle(X, Y, 64.0f, 64.0f, 46.0f)) - 8.5f; }, L, M);   // outer race (band 37.5..54.5)
			R.Shape([](float X, float Y) { return FMath::Abs(SdCircle(X, Y, 64.0f, 64.0f, 31.0f)) - 5.0f; }, D, D);   // cage ring (band 26..36)
			for (int32 i = 0; i < 10; ++i)
			{
				const float A = 2.0f * PI * static_cast<float>(i) / 10.0f + 0.31f;
				const float Bx = 64.0f + FMath::Cos(A) * 32.0f;
				const float By = 64.0f + FMath::Sin(A) * 32.0f;
				R.ShapeCircle(Bx, By, 6.8f, L, M);   // ball (radius 6.8 > cage band half-width 5 → wins over the cage ring)
				R.ShapeCircle(Bx - 1.8f, By - 1.8f, 2.2f, FLinearColor(1.0f, 1.0f, 1.0f), L);
			}
			R.Shape([](float X, float Y) { return FMath::Abs(SdCircle(X, Y, 64.0f, 64.0f, 20.0f)) - 6.0f; }, M, D);   // inner race (band 14..26)
		}

		void DrawFastenersCell(FCellRaster& R)
		{
			// Bolt (diagonal, thread ridges), hex head, a ring-shaped nut (hole = tile) and a washer/rivet.
			const FLinearColor L(0.92f, 0.94f, 0.97f), M(0.62f, 0.66f, 0.74f), D(0.34f, 0.38f, 0.46f);
			R.ShapeCapsule(40.0f, 40.0f, 98.0f, 98.0f, 7.5f, M, D);
			for (int32 i = 0; i < 4; ++i)
			{
				const float T = 58.0f + 11.0f * static_cast<float>(i);
				R.ShapeCapsule(T - 9.5f, T + 9.5f, T + 9.5f, T - 9.5f, 2.7f, L, D); // ridge crossing the shaft, sticks out on both sides
			}
			R.ShapeBox(38.0f, 38.0f, 20.0f, 20.0f, 8.0f, 45.0f, L, M);            // bolt head
			R.Shape([](float X, float Y) { return FMath::Abs(SdCircle(X, Y, 94.0f, 34.0f, 19.0f)) - 9.5f; }, L, M);  // nut (band 9.5..28.5)
			R.Shape([](float X, float Y) { return FMath::Abs(SdCircle(X, Y, 34.0f, 96.0f, 13.0f)) - 6.5f; }, M, D);  // washer (band 6.5..19.5)
		}

		void DrawServoDriveCell(FCellRaster& R)
		{
			// Orange servo case + white output disc with a horn arm sticking out, wires and mounting tabs.
			const FLinearColor OL(0.99f, 0.58f, 0.24f), OM(0.88f, 0.42f, 0.12f), OD(0.52f, 0.20f, 0.05f);
			const FLinearColor L(0.92f, 0.94f, 0.97f), M(0.64f, 0.68f, 0.76f), D(0.30f, 0.33f, 0.40f);
			R.ShapeCapsule(36.0f, 62.0f, 10.0f, 54.0f, 3.6f, D, D);
			R.ShapeCapsule(36.0f, 74.0f, 8.0f, 74.0f, 3.6f, FLinearColor(0.88f, 0.28f, 0.26f), FLinearColor(0.60f, 0.14f, 0.14f));
			R.ShapeCapsule(36.0f, 86.0f, 10.0f, 94.0f, 3.6f, FLinearColor(0.36f, 0.76f, 0.42f), FLinearColor(0.16f, 0.48f, 0.24f));
			// mounting tabs (stick out below the case)
			R.ShapeBox(28.0f, 106.0f, 14.0f, 6.0f, 3.0f, 0.0f, M, D);
			R.ShapeBox(100.0f, 106.0f, 14.0f, 6.0f, 3.0f, 0.0f, M, D);
			R.ShapeCircle(28.0f, 106.0f, 2.6f, D, D);
			R.ShapeCircle(100.0f, 106.0f, 2.6f, D, D);
			// top cap + orange case
			R.ShapeBox(64.0f, 40.0f, 24.0f, 8.0f, 3.5f, 0.0f, OM, OD);
			R.ShapeBox(64.0f, 84.0f, 30.0f, 22.0f, 8.0f, 0.0f, OL, OD);
			// horn arm (crosses above the case top; its centre will be covered by the output disc)
			R.ShapeBox(64.0f, 58.0f, 37.0f, 5.6f, 3.0f, -24.0f, L, M);
			R.ShapeCircle(64.0f - 33.0f, 58.0f + 14.7f, 4.6f, M, D);
			R.ShapeCircle(64.0f + 33.0f, 58.0f - 14.7f, 4.6f, M, D);
			// white output disc on top
			R.ShapeCircle(64.0f, 58.0f, 19.0f, L, M);
		}

		void DrawEnergyCellCell(FCellRaster& R)
		{
			// Metallic casing frame (bars) + glowing energy ring + white lightning bolt in the dark opening + terminals.
			const FLinearColor GL(0.48f, 0.98f, 0.84f), GM(0.16f, 0.78f, 0.66f), GD(0.06f, 0.40f, 0.36f);
			const FLinearColor L(0.88f, 0.91f, 0.95f), M(0.56f, 0.60f, 0.68f), D(0.28f, 0.31f, 0.38f);
			R.ShapeBox(44.0f, 22.0f, 10.0f, 11.0f, 3.0f, 0.0f, L, M);
			R.ShapeBox(84.0f, 22.0f, 10.0f, 11.0f, 3.0f, 0.0f, L, M);
			R.ShapeCapsule(28.0f, 44.0f, 28.0f, 104.0f, 9.0f, L, M);
			R.ShapeCapsule(100.0f, 44.0f, 100.0f, 104.0f, 9.0f, L, M);
			R.ShapeCapsule(28.0f, 42.0f, 100.0f, 42.0f, 9.0f, L, M);
			R.ShapeCapsule(28.0f, 104.0f, 100.0f, 104.0f, 9.0f, M, D);
			for (int32 Sx = -1; Sx <= 1; Sx += 2)
			{
				for (int32 Sy = -1; Sy <= 1; Sy += 2)
				{
					R.ShapeCircle(64.0f + 36.0f * Sx, 73.0f + 31.0f * Sy, 4.2f, L, D);
				}
			}
			// glowing ring (band radii 15.5..32.5)
			R.Shape([](float X, float Y) { return FMath::Abs(SdCircle(X, Y, 64.0f, 72.0f, 24.0f)) - 8.5f; }, GL, GD);
			R.Shape([](float X, float Y) { return FMath::Abs(SdCircle(X, Y, 64.0f, 72.0f, 24.0f)) - 3.0f; }, Mix(GL, FLinearColor::White, 0.35f), GM);
			// lightning bolt in the opening
			R.ShapePoly(Poly({ FVector2D(71, 42), FVector2D(49, 72), FVector2D(62, 72), FVector2D(56, 102), FVector2D(81, 64), FVector2D(67, 64), FVector2D(77, 42) }),
				FLinearColor(1.0f, 1.0f, 1.0f), GL);
		}

		void DrawCompositePlateCell(FCellRaster& R)
		{
			// Three laminated layers: dark cobalt base, bright cobalt mid layer, steel face (each layer peeks out below the upper one).
			const FLinearColor L(0.80f, 0.86f, 0.95f), M(0.48f, 0.54f, 0.66f), D(0.22f, 0.26f, 0.36f);
			const FLinearColor BL(0.38f, 0.66f, 0.99f), BM(0.22f, 0.44f, 0.88f), BD(0.10f, 0.24f, 0.64f);
			const float Ang = -9.0f;
			R.ShapeBox(64.0f, 92.0f, 46.0f, 20.0f, 8.0f, Ang, BD, FLinearColor(0.06f, 0.14f, 0.40f));
			R.ShapeBox(64.0f, 79.0f, 46.0f, 20.0f, 8.0f, Ang, BL, BM);
			R.ShapeBox(64.0f, 62.0f, 46.0f, 20.0f, 8.0f, Ang, L, M);
			// thin bright seam on the steel face edge (sticks out above the top layer's upper edge)
			R.ShapeCapsule(26.0f, 46.0f, 98.0f, 35.0f, 2.4f, FLinearColor(1.0f, 1.0f, 1.0f), L);
			R.ShapeCircle(30.0f, 60.0f, 5.0f, L, D);
			R.ShapeCircle(98.0f, 49.0f, 5.0f, L, D);
		}

		void DrawPhiloniteCoreCell(FCellRaster& R)
		{
			// Steel containment ring with 4 clamps + violet halo ring + a faceted glowing crystal (4 triangular facets).
			const FLinearColor VL(0.96f, 0.74f, 1.0f), VM(0.66f, 0.32f, 0.97f), VD(0.30f, 0.11f, 0.56f);
			const FLinearColor L(0.88f, 0.91f, 0.95f), M(0.56f, 0.60f, 0.68f), D(0.26f, 0.29f, 0.36f);
			// free sparks
			R.ShapeCircle(20.0f, 24.0f, 5.0f, VL, VM);
			R.ShapeCircle(108.0f, 102.0f, 5.5f, VL, VM);
			R.ShapeCircle(106.0f, 20.0f, 4.0f, VL, VM);
			// steel containment ring (band 40..52)
			R.Shape([](float X, float Y) { return FMath::Abs(SdCircle(X, Y, 64.0f, 64.0f, 46.0f)) - 6.0f; }, L, M);
			// 4 clamps on the ring diagonals
			for (int32 i = 0; i < 4; ++i)
			{
				const float A = 2.0f * PI * static_cast<float>(i) / 4.0f + PI * 0.25f;
				R.ShapeBox(64.0f + FMath::Cos(A) * 46.0f, 64.0f + FMath::Sin(A) * 46.0f, 9.5f, 9.5f, 3.5f, 45.0f, M, D);
			}
			// violet halo ring (band 30..38)
			R.Shape([](float X, float Y) { return FMath::Abs(SdCircle(X, Y, 64.0f, 64.0f, 34.0f)) - 4.0f; }, VL, VD);
			// faceted crystal (4 triangles around the centre)
			const FVector2D C(64.0f, 64.0f), T(64.0f, 30.0f), Rr(90.0f, 64.0f), B(64.0f, 98.0f), Lf(38.0f, 64.0f);
			R.ShapePoly(Poly({ C, T, Lf }), FLinearColor(1.0f, 0.93f, 1.0f), VL);
			R.ShapePoly(Poly({ C, T, Rr }), VL, VM);
			R.ShapePoly(Poly({ C, Lf, B }), VM, VD);
			R.ShapePoly(Poly({ C, Rr, B }), Mix(VM, VD, 0.45f), VD);
		}

		void DrawGyroStabilizerCell(FCellRaster& R)
		{
			// Three tilted gimbal ring bands (steel, cyan, violet) with end caps + bright cyan core sphere.
			const FLinearColor L(0.90f, 0.93f, 0.98f), M(0.56f, 0.60f, 0.68f), D(0.28f, 0.31f, 0.38f);
			const FLinearColor CL(0.54f, 0.95f, 1.0f), CD(0.14f, 0.56f, 0.82f);
			const FLinearColor VL(0.93f, 0.66f, 1.0f), VD(0.48f, 0.20f, 0.80f);
			auto EllipseRing = [](float rx, float ry, float halfW, float AngleDeg)
			{
				const float A = FMath::DegreesToRadians(AngleDeg);
				const float Ca = FMath::Cos(A), Sa = FMath::Sin(A);
				const float MinR = FMath::Min(rx, ry);
				return [=](float X, float Y)
				{
					const float Dx = X - 64.0f, Dy = Y - 64.0f;
					const float Lx = Dx * Ca + Dy * Sa;
					const float Ly = -Dx * Sa + Dy * Ca;
					const float K = FMath::Sqrt((Lx * Lx) / (rx * rx) + (Ly * Ly) / (ry * ry));
					return FMath::Abs(K - 1.0f) * MinR - halfW;
				};
			};
			R.Shape(EllipseRing(47.0f, 19.0f, 5.6f, -18.0f), L, M);
			R.Shape(EllipseRing(21.0f, 48.0f, 5.6f, 20.0f), CL, CD);
			R.Shape(EllipseRing(46.0f, 23.0f, 5.0f, 54.0f), VL, VD);
			// end caps of the outer horizontal ring
			R.ShapeCircle(64.0f + FMath::Cos(FMath::DegreesToRadians(-18.0f)) * 47.0f, 64.0f + FMath::Sin(FMath::DegreesToRadians(-18.0f)) * 47.0f, 7.5f, L, M);
			R.ShapeCircle(64.0f - FMath::Cos(FMath::DegreesToRadians(-18.0f)) * 47.0f, 64.0f - FMath::Sin(FMath::DegreesToRadians(-18.0f)) * 47.0f, 7.5f, L, M);
			// core sphere (deep SDF → wins inside the rings)
			R.ShapeCircle(64.0f, 64.0f, 15.0f, Mix(CL, FLinearColor::White, 0.40f), CD);
		}

		void DrawIonThrusterCell(FCellRaster& R)
		{
			// Ion engine: metallic body with orange band rims, open nozzle bell (outline + glowing throat) and cyan ion plumes.
			const FLinearColor L(0.86f, 0.90f, 0.95f), M(0.54f, 0.58f, 0.66f), D(0.26f, 0.29f, 0.36f);
			const FLinearColor OL(0.99f, 0.58f, 0.24f), OD(0.84f, 0.38f, 0.10f);
			const FLinearColor CL(0.66f, 0.98f, 1.0f), CM(0.24f, 0.76f, 0.99f), CD(0.12f, 0.38f, 0.86f);
			// ion plumes to the right
			R.ShapeCapsule(84.0f, 64.0f, 118.0f, 64.0f, 6.0f, FLinearColor(1.0f, 1.0f, 1.0f), CM);
			R.ShapeCapsule(84.0f, 56.0f, 112.0f, 42.0f, 4.2f, CL, CM);
			R.ShapeCapsule(84.0f, 72.0f, 112.0f, 86.0f, 4.2f, CL, CM);
			R.ShapeCircle(116.0f, 28.0f, 4.2f, CL, CM);
			R.ShapeCircle(114.0f, 100.0f, 4.2f, CL, CM);
			// nozzle bell outline: top + bottom walls + glowing throat
			R.ShapeCapsule(42.0f, 48.0f, 78.0f, 34.0f, 5.5f, L, M);
			R.ShapeCapsule(42.0f, 80.0f, 78.0f, 94.0f, 5.5f, M, D);
			R.ShapeCapsule(78.0f, 36.0f, 78.0f, 92.0f, 5.0f, CL, CM);
			// engine body + orange band rims (half-width 23 vs body 21 → rims stick out at the top/bottom edges)
			R.ShapeBox(28.0f, 64.0f, 21.0f, 24.0f, 6.0f, 0.0f, M, D);
			R.ShapeBox(28.0f, 41.0f, 23.0f, 5.0f, 2.5f, 0.0f, OL, OD);
			R.ShapeBox(28.0f, 87.0f, 23.0f, 5.0f, 2.5f, 0.0f, OL, OD);
			R.ShapeCircle(8.0f, 64.0f, 5.5f, L, D);
		}

		struct FAtlasState
		{
			TStrongObjectPtr<UTexture2D> Texture;
			FSlateBrush Brush;
			TMap<FName, int32> Cells;
			bool bBuilt = false;
		};

		FAtlasState& GetAtlas()
		{
			static FAtlasState* State = new FAtlasState();
			return *State;
		}

		void RasteriseCell(const FCellRaster& R, TArray<uint8>& Pixels, int32 CellIndex)
		{
			const int32 Col = CellIndex % GAtlasCols;
			const int32 Row = CellIndex / GAtlasCols;
			const FLinearColor BgTop(0.255f, 0.275f, 0.325f), BgBot(0.145f, 0.160f, 0.190f);
			for (int32 Y = 0; Y < GCell; ++Y)
			{
				for (int32 X = 0; X < GCell; ++X)
				{
					const float Px = static_cast<float>(X) + 0.5f;
					const float Py = static_cast<float>(Y) + 0.5f;
					const float DBg = SdRoundBox(Px, Py, 64.0f, 64.0f, 62.0f, 62.0f, 24.0f);
					const float BgCov = FMath::Clamp(0.5f - DBg, 0.0f, 1.0f);
					if (BgCov <= 0.001f)
					{
						continue; // atlas cleared to transparent
					}
					FLinearColor Bg = Mix(BgTop, BgBot, static_cast<float>(Y) / static_cast<float>(GCell - 1));
					// subtle top rim highlight on the tile
					const float Rim = FMath::Clamp(1.0f - FMath::Abs(DBg + 1.6f) / 1.6f, 0.0f, 1.0f);
					Bg = Mix(Bg, FLinearColor(0.60f, 0.64f, 0.72f, 1.0f), Rim * 0.35f);

					const int32 I = Y * GCell + X;
					const float D = R.Dist.IsValidIndex(I) ? R.Dist[I] : 1e6f;
					FLinearColor Out = Bg;
					if (D < 1.0f)
					{
						const float Cov = FMath::Clamp(0.5f - D, 0.0f, 1.0f);
						FLinearColor Base = R.Col[I];
						// cheap directional lighting: top-left brighter, bottom-right darker
						const float Lit = FMath::Clamp(1.10f + 0.30f * (-((Px - 64.0f) / 128.0f + (Py - 64.0f) / 128.0f)), 0.74f, 1.42f);
						// dark rim near the shape edge for definition
						const float Edge = FMath::Clamp(1.0f - (-D) / 2.6f, 0.0f, 1.0f);
						const float EdgeMul = 1.0f - 0.30f * Edge * Edge;
						const float Mul = Lit * EdgeMul;
						const FLinearColor ShapeCol(FMath::Clamp(Base.R * Mul, 0.0f, 1.0f), FMath::Clamp(Base.G * Mul, 0.0f, 1.0f), FMath::Clamp(Base.B * Mul, 0.0f, 1.0f), 1.0f);
						Out = Mix(Bg, ShapeCol, Cov);
					}

					const int32 Ax = Col * GCell + X;
					const int32 Ay = Row * GCell + Y;
					uint8* Dst = &Pixels[(Ay * GAtlasW + Ax) * 4];
					Dst[0] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Out.B * 255.0f), 0, 255));
					Dst[1] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Out.G * 255.0f), 0, 255));
					Dst[2] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(Out.R * 255.0f), 0, 255));
					Dst[3] = static_cast<uint8>(FMath::Clamp(FMath::RoundToInt(BgCov * 242.0f), 0, 255));
				}
			}
		}

		void BuildCell(FAtlasState& S, TArray<uint8>& Pixels, int32 Cell, std::initializer_list<const TCHAR*> Names, TFunctionRef<void(FCellRaster&)> Draw)
		{
			FCellRaster R;
			R.Begin();
			Draw(R);
			RasteriseCell(R, Pixels, Cell);
			for (const TCHAR* Name : Names)
			{
				S.Cells.Add(FName(Name), Cell);
			}
		}

		void BuildAtlas(FAtlasState& S)
		{
			if (S.bBuilt)
			{
				return;
			}
			S.bBuilt = true;

			TArray<uint8> Pixels;
			Pixels.SetNumZeroed(GAtlasW * GAtlasH * 4);

			int32 Cell = 0;
			// Row 0: raw materials
			BuildCell(S, Pixels, Cell++, { TEXT("stone"), TEXT("stone_block_item") }, [](FCellRaster& R)
			{
				DrawRockBlob(R, CStoneL, CStoneD, 1.3f, 66.0f, 72.0f, 38.0f, 1);
				R.Line(42.0f, 78.0f, 58.0f, 88.0f, 1.6f, CStoneD);
				R.Line(70.0f, 84.0f, 88.0f, 78.0f, 1.6f, CStoneD);
			});
			BuildCell(S, Pixels, Cell++, { TEXT("soil") }, [](FCellRaster& R)
			{
				R.ShapePoly(Poly({ FVector2D(16, 100), FVector2D(28, 82), FVector2D(44, 64), FVector2D(64, 52), FVector2D(84, 62), FVector2D(100, 80), FVector2D(112, 100) }), CSoilL, CSoilD);
				R.ShapeCircle(44.0f, 86.0f, 6.0f, CSoilD, CSoilD);
				R.ShapeCircle(82.0f, 88.0f, 5.0f, CSoilD, CSoilD);
				R.ShapeCircle(64.0f, 74.0f, 4.5f, Mix(CSoilL, FLinearColor::White, 0.25f), CSoilL);
				R.Line(28.0f, 98.0f, 100.0f, 98.0f, 3.0f, CSoilD);
			});
			BuildCell(S, Pixels, Cell++, { TEXT("sand") }, [](FCellRaster& R)
			{
				R.ShapePoly(Poly({ FVector2D(16, 100), FVector2D(34, 80), FVector2D(58, 66), FVector2D(78, 52), FVector2D(94, 68), FVector2D(108, 86), FVector2D(112, 100) }), CSandL, CSandD);
				R.ShapeCircle(50.0f, 86.0f, 4.0f, CSandD, CSandD);
				R.ShapeCircle(78.0f, 84.0f, 3.5f, CSandD, CSandD);
				R.ShapeCircle(66.0f, 68.0f, 3.5f, CSandD, CSandD);
				R.ShapeCircle(90.0f, 92.0f, 3.0f, CSandD, CSandD);
				R.Line(26.0f, 98.0f, 102.0f, 98.0f, 3.0f, CSandD);
			});
			BuildCell(S, Pixels, Cell++, { TEXT("fiber"), TEXT("plant_fiber") }, [](FCellRaster& R)
			{
				R.ShapeCapsule(56.0f, 104.0f, 36.0f, 36.0f, 7.0f, CFiberL, CFiberD);
				R.ShapeCapsule(64.0f, 104.0f, 66.0f, 24.0f, 7.0f, CFiberL, CFiberD);
				R.ShapeCapsule(72.0f, 104.0f, 94.0f, 42.0f, 7.0f, CFiberL, CFiberD);
				R.ShapeCapsule(64.0f, 104.0f, 64.0f, 112.0f, 12.0f, FLinearColor(0.72f, 0.60f, 0.34f, 1.0f), FLinearColor(0.50f, 0.40f, 0.20f, 1.0f));
				R.Line(36.0f, 50.0f, 40.0f, 84.0f, 1.5f, Mix(CFiberL, FLinearColor::White, 0.35f));
			});
			BuildCell(S, Pixels, Cell++, { TEXT("log"), TEXT("wood_log") }, [](FCellRaster& R) { DrawLogCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("plank") }, [](FCellRaster& R)
			{
				R.ShapeBox(64.0f, 64.0f, 48.0f, 18.0f, 6.0f, -16.0f, CPlankL, CPlankD);
				R.Line(28.0f, 56.0f, 96.0f, 76.0f, 1.6f, CPlankD);
				R.Line(34.0f, 78.0f, 102.0f, 96.0f, 1.6f, CPlankD);
			});
			BuildCell(S, Pixels, Cell++, { TEXT("stick") }, [](FCellRaster& R)
			{
				R.ShapeCapsule(26.0f, 100.0f, 96.0f, 28.0f, 7.0f, CPlankL, CWoodD);
				R.ShapeCapsule(46.0f, 104.0f, 104.0f, 62.0f, 6.0f, CPlankL, CWoodD);
			});
			BuildCell(S, Pixels, Cell++, { TEXT("ingot"), TEXT("iron_ingot") }, [](FCellRaster& R) { DrawIngotCell(R, CSteelL, CSteelD); });

			// Row 1: processed materials + blocks + common ores
			BuildCell(S, Pixels, Cell++, { TEXT("ingot_copper"), TEXT("copper_ingot") }, [](FCellRaster& R) { DrawIngotCell(R, CCopperL, CCopperD); });
			BuildCell(S, Pixels, Cell++, { TEXT("nail") }, [](FCellRaster& R)
			{
				for (int32 i = 0; i < 3; ++i)
				{
					const float X = 36.0f + 28.0f * static_cast<float>(i);
					R.ShapeBox(X, 38.0f, 11.0f, 5.0f, 2.0f, 0.0f, CSteelL, CSteelM);
					R.ShapeCapsule(X, 44.0f, X, 98.0f, 4.0f, CSteelL, CSteelD);
				}
			});
			BuildCell(S, Pixels, Cell++, { TEXT("frame") }, [](FCellRaster& R)
			{
				R.ShapeBox(64.0f, 26.0f, 44.0f, 9.0f, 3.0f, 0.0f, CPlankL, CWoodM);
				R.ShapeBox(64.0f, 102.0f, 44.0f, 9.0f, 3.0f, 0.0f, CPlankL, CWoodD);
				R.ShapeBox(26.0f, 64.0f, 9.0f, 34.0f, 3.0f, 0.0f, CPlankL, CWoodM);
				R.ShapeBox(102.0f, 64.0f, 9.0f, 34.0f, 3.0f, 0.0f, CWoodM, CWoodD);
			});
			BuildCell(S, Pixels, Cell++, { TEXT("block_wood"), TEXT("wood_block_item") }, [](FCellRaster& R) { DrawCubeCell(R, true); });
			BuildCell(S, Pixels, Cell++, { TEXT("block_stone"), TEXT("stone_block_item") }, [](FCellRaster& R) { DrawCubeCell(R, false); });
			BuildCell(S, Pixels, Cell++, { TEXT("ore") }, [](FCellRaster& R) { DrawOreCell(R, FLinearColor(0.72f, 0.78f, 0.90f, 1.0f), FLinearColor(0.34f, 0.42f, 0.62f, 1.0f), 0.4f, 3, 8.0f); });
			BuildCell(S, Pixels, Cell++, { TEXT("ore_iron"), TEXT("iron_ore") }, [](FCellRaster& R) { DrawOreCell(R, FLinearColor(0.88f, 0.72f, 0.56f, 1.0f), FLinearColor(0.56f, 0.36f, 0.22f, 1.0f), 1.1f, 4, 7.5f); });
			BuildCell(S, Pixels, Cell++, { TEXT("ore_copper"), TEXT("copper_ore") }, [](FCellRaster& R) { DrawOreCell(R, FLinearColor(1.0f, 0.64f, 0.34f, 1.0f), FLinearColor(0.72f, 0.32f, 0.12f, 1.0f), 2.2f, 4, 7.5f); });

			// Row 2: rarer ores, gems and tools
			BuildCell(S, Pixels, Cell++, { TEXT("ore_gold"), TEXT("gold_ore") }, [](FCellRaster& R) { DrawOreCell(R, CGoldL, CGoldD, 3.0f, 4, 8.0f); });
			BuildCell(S, Pixels, Cell++, { TEXT("ore_silver"), TEXT("silver_ore") }, [](FCellRaster& R) { DrawOreCell(R, FLinearColor(0.95f, 0.97f, 1.0f, 1.0f), FLinearColor(0.62f, 0.68f, 0.78f, 1.0f), 0.7f, 4, 7.5f); });
			BuildCell(S, Pixels, Cell++, { TEXT("ore_uranium"), TEXT("uranium_ore") }, [](FCellRaster& R) { DrawOreCell(R, FLinearColor(0.72f, 1.0f, 0.36f, 1.0f), FLinearColor(0.30f, 0.66f, 0.16f, 1.0f), 1.9f, 4, 7.5f); });
			BuildCell(S, Pixels, Cell++, { TEXT("ore_cobalt"), TEXT("cobalt_ore") }, [](FCellRaster& R) { DrawOreCell(R, FLinearColor(0.48f, 0.70f, 1.0f, 1.0f), FLinearColor(0.16f, 0.32f, 0.80f, 1.0f), 2.6f, 4, 7.5f); });
			BuildCell(S, Pixels, Cell++, { TEXT("ore_philonite"), TEXT("philonite_ore") }, [](FCellRaster& R)
			{
				DrawRockBlob(R, CCharcoal, CCharcoalD, 0.9f, 66.0f, 74.0f, 37.0f, 0);
				R.ShapePoly(Poly({ FVector2D(56, 40), FVector2D(74, 26), FVector2D(84, 52), FVector2D(64, 70) }), FLinearColor(0.86f, 0.62f, 1.0f, 1.0f), FLinearColor(0.52f, 0.24f, 0.82f, 1.0f));
				R.ShapePoly(Poly({ FVector2D(42, 62), FVector2D(62, 56), FVector2D(72, 80), FVector2D(50, 90) }), FLinearColor(0.78f, 0.52f, 0.98f, 1.0f), FLinearColor(0.42f, 0.18f, 0.72f, 1.0f));
				R.ShapePoly(Poly({ FVector2D(78, 62), FVector2D(96, 60), FVector2D(98, 82), FVector2D(82, 88) }), FLinearColor(0.82f, 0.58f, 1.0f, 1.0f), FLinearColor(0.46f, 0.20f, 0.76f, 1.0f));
			});
			BuildCell(S, Pixels, Cell++, { TEXT("gem"), TEXT("gem_green") }, [](FCellRaster& R) { DrawGemCell(R, CGreenGemL, CGreenGemM, CGreenGemD); });
			BuildCell(S, Pixels, Cell++, { TEXT("tool_pickaxe") }, [](FCellRaster& R) { DrawPickaxeCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("tool_axe") }, [](FCellRaster& R) { DrawAxeCell(R); });

			// Row 3: remaining tools, misc, water skin, blue gem
			BuildCell(S, Pixels, Cell++, { TEXT("tool_hammer") }, [](FCellRaster& R) { DrawHammerCell(R, false); });
			BuildCell(S, Pixels, Cell++, { TEXT("tool_mallet") }, [](FCellRaster& R) { DrawHammerCell(R, true); });
			BuildCell(S, Pixels, Cell++, { TEXT("misc") }, [](FCellRaster& R)
			{
				R.ShapeBox(64.0f, 68.0f, 38.0f, 36.0f, 7.0f, 0.0f, CPlankL, CWoodM);
				R.Line(28.0f, 34.0f, 100.0f, 102.0f, 3.5f, CWoodD);
				R.Line(100.0f, 34.0f, 28.0f, 102.0f, 3.5f, CWoodD);
				R.ShapeBox(64.0f, 68.0f, 12.0f, 12.0f, 4.0f, 0.0f, CSteelL, CSteelD);
			});
			BuildCell(S, Pixels, Cell++, { TEXT("water_skin"), TEXT("bottle"), TEXT("water") }, [](FCellRaster& R)
			{
				const FLinearColor BL(0.55f, 0.86f, 1.0f, 1.0f), BD(0.14f, 0.42f, 0.80f, 1.0f);
				R.ShapeBox(64.0f, 76.0f, 25.0f, 32.0f, 13.0f, 0.0f, BL, BD);
				R.ShapeBox(64.0f, 32.0f, 11.0f, 15.0f, 4.0f, 0.0f, FLinearColor(0.82f, 0.86f, 0.92f, 1.0f), FLinearColor(0.52f, 0.58f, 0.66f, 1.0f));
				R.ShapeBox(64.0f, 17.0f, 13.0f, 6.0f, 3.0f, 0.0f, FLinearColor(0.92f, 0.58f, 0.30f, 1.0f), FLinearColor(0.62f, 0.34f, 0.14f, 1.0f));
				R.Line(52.0f, 58.0f, 52.0f, 92.0f, 2.4f, FLinearColor(1.0f, 1.0f, 1.0f, 1.0f));
			});
			BuildCell(S, Pixels, Cell++, { TEXT("gem_blue") }, [](FCellRaster& R) { DrawGemCell(R, CBlueGemL, CBlueGemM, CBlueGemD); });

			// Row 4: Stage 5 crafting components (placed on the next atlas row explicitly: cells 32..)
			Cell = GAtlasCols * 4;
			BuildCell(S, Pixels, Cell++, { TEXT("ingot_gold"), TEXT("gold_ingot") }, [](FCellRaster& R) { DrawIngotCell(R, CGoldL, CGoldD); });
			BuildCell(S, Pixels, Cell++, { TEXT("ingot_silver"), TEXT("silver_ingot") }, [](FCellRaster& R)
			{
				DrawIngotCell(R, FLinearColor(0.95f, 0.97f, 1.0f, 1.0f), FLinearColor(0.62f, 0.68f, 0.78f, 1.0f));
			});
			BuildCell(S, Pixels, Cell++, { TEXT("ingot_uranium"), TEXT("uranium_ingot") }, [](FCellRaster& R)
			{
				DrawIngotCell(R, FLinearColor(0.78f, 1.0f, 0.48f, 1.0f), FLinearColor(0.32f, 0.68f, 0.18f, 1.0f));
			});
			BuildCell(S, Pixels, Cell++, { TEXT("ingot_cobalt"), TEXT("cobalt_ingot") }, [](FCellRaster& R)
			{
				DrawIngotCell(R, FLinearColor(0.48f, 0.68f, 1.0f, 1.0f), FLinearColor(0.16f, 0.34f, 0.82f, 1.0f));
			});
			BuildCell(S, Pixels, Cell++, { TEXT("ingot_philonite"), TEXT("philonite_ingot") }, [](FCellRaster& R)
			{
				DrawIngotCell(R, FLinearColor(0.88f, 0.64f, 1.0f, 1.0f), FLinearColor(0.50f, 0.22f, 0.84f, 1.0f));
			});
			BuildCell(S, Pixels, Cell++, { TEXT("steel_plate") }, [](FCellRaster& R) { DrawSteelPlateCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("gear") }, [](FCellRaster& R) { DrawGearCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("wire") }, [](FCellRaster& R) { DrawWireCell(R); });

			// Row 5: circuit, motor, edible food items (berries, mushroom)
			BuildCell(S, Pixels, Cell++, { TEXT("circuit") }, [](FCellRaster& R) { DrawCircuitCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("motor") }, [](FCellRaster& R) { DrawMotorCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("berries") }, [](FCellRaster& R)
			{
				// leaves + berry cluster
				const FLinearColor LL(0.44f, 0.74f, 0.36f, 1.0f), LD(0.16f, 0.44f, 0.20f, 1.0f);
				R.ShapePoly(Poly({ FVector2D(64, 42), FVector2D(38, 20), FVector2D(18, 32), FVector2D(46, 50) }), LL, LD);
				R.ShapePoly(Poly({ FVector2D(66, 40), FVector2D(94, 16), FVector2D(112, 28), FVector2D(84, 48) }), LL, LD);
				const FLinearColor BL(0.98f, 0.34f, 0.40f, 1.0f), BM(0.80f, 0.13f, 0.23f, 1.0f), BD(0.48f, 0.06f, 0.14f, 1.0f);
				R.ShapeCircle(44.0f, 64.0f, 17.0f, BM, BD);
				R.ShapeCircle(86.0f, 62.0f, 16.0f, BM, BD);
				R.ShapeCircle(65.0f, 44.0f, 15.0f, BM, BD);
				R.ShapeCircle(51.0f, 88.0f, 18.0f, BL, BM);
				R.ShapeCircle(83.0f, 86.0f, 17.0f, BL, BM);
				R.ShapeCircle(66.0f, 62.0f, 20.0f, BL, BM);
				const FLinearColor Hi(1.0f, 0.84f, 0.86f, 1.0f);
				R.ShapeCircle(59.0f, 54.0f, 4.2f, Hi, Hi);
				R.ShapeCircle(45.0f, 81.0f, 3.8f, Hi, Hi);
				R.ShapeCircle(77.0f, 79.0f, 3.6f, Hi, Hi);
			});
			BuildCell(S, Pixels, Cell++, { TEXT("mushroom") }, [](FCellRaster& R)
			{
				const FLinearColor CL(0.76f, 0.52f, 0.33f, 1.0f), CM(0.54f, 0.32f, 0.18f, 1.0f), CD(0.34f, 0.18f, 0.09f, 1.0f);
				// domed cap
				TArray<FVector2D> Cap;
				Cap.Reserve(18);
				Cap.Add(FVector2D(14.0f, 64.0f));
				for (int32 i = 0; i <= 14; ++i)
				{
					const float A = PI + PI * static_cast<float>(i) / 14.0f;
					Cap.Add(FVector2D(64.0f + FMath::Cos(A) * 50.0f, 64.0f + FMath::Sin(A) * 44.0f));
				}
				Cap.Add(FVector2D(114.0f, 64.0f));
				R.ShapePoly(Cap, CL, CM);
				// underside gills band + stem
				R.ShapeBox(64.0f, 67.0f, 46.0f, 5.0f, 4.0f, 0.0f, FLinearColor(0.88f, 0.76f, 0.58f, 1.0f), FLinearColor(0.62f, 0.48f, 0.32f, 1.0f));
				R.ShapeBox(64.0f, 94.0f, 13.0f, 22.0f, 6.0f, 0.0f, FLinearColor(0.93f, 0.87f, 0.76f, 1.0f), FLinearColor(0.66f, 0.58f, 0.46f, 1.0f));
				// spots on the cap
				const FLinearColor SL(0.97f, 0.90f, 0.76f, 1.0f), SD(0.86f, 0.76f, 0.60f, 1.0f);
				R.ShapeCircle(46.0f, 46.0f, 6.5f, SL, SD);
				R.ShapeCircle(78.0f, 34.0f, 5.5f, SL, SD);
				R.ShapeCircle(90.0f, 54.0f, 4.5f, SL, SD);
				R.ShapeCircle(62.0f, 28.0f, 4.0f, SL, SD);
			});
			// Row 5 tail (cells 44..47): Stage 5.1 drill tool icons — tool_drill_1..4 (Pulse Borer, Wide Bore, Tunnel
			// Cutter, Directional Drill). The atlas stays 8x6; these four cells complete the last row exactly.
			BuildCell(S, Pixels, Cell++, { TEXT("tool_drill_1") }, [](FCellRaster& R) { DrawDrillCell(R, 0); });
			BuildCell(S, Pixels, Cell++, { TEXT("tool_drill_2") }, [](FCellRaster& R) { DrawDrillCell(R, 1); });
			BuildCell(S, Pixels, Cell++, { TEXT("tool_drill_3") }, [](FCellRaster& R) { DrawDrillCell(R, 2); });
			BuildCell(S, Pixels, Cell++, { TEXT("tool_drill_4") }, [](FCellRaster& R) { DrawDrillCell(R, 3); });

			// Row 6 + 7 (cells 48..58): Stage 5.2 component icons — comp_<id> (own palette, see DrawItemIcon).
			Cell = GAtlasCols * 6;
			BuildCell(S, Pixels, Cell++, { TEXT("comp_metal_pipe") }, [](FCellRaster& R) { DrawMetalPipeCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("comp_metal_grid") }, [](FCellRaster& R) { DrawMetalGridCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("comp_copper_coil") }, [](FCellRaster& R) { DrawCopperCoilCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("comp_bearing") }, [](FCellRaster& R) { DrawBearingCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("comp_fasteners") }, [](FCellRaster& R) { DrawFastenersCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("comp_servo_drive") }, [](FCellRaster& R) { DrawServoDriveCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("comp_energy_cell") }, [](FCellRaster& R) { DrawEnergyCellCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("comp_composite_plate") }, [](FCellRaster& R) { DrawCompositePlateCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("comp_philonite_core") }, [](FCellRaster& R) { DrawPhiloniteCoreCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("comp_gyro_stabilizer") }, [](FCellRaster& R) { DrawGyroStabilizerCell(R); });
			BuildCell(S, Pixels, Cell++, { TEXT("comp_ion_thruster") }, [](FCellRaster& R) { DrawIonThrusterCell(R); });
			// Remaining cells stay fully transparent (the atlas buffer is zero-initialised).
			(void)Cell;

			UTexture2D* Tex = UTexture2D::CreateTransient(GAtlasW, GAtlasH, PF_B8G8R8A8, NAME_None, MakeArrayView(Pixels.GetData(), Pixels.Num()));
			if (!Tex)
			{
				return;
			}
			Tex->SRGB = true;
			Tex->Filter = TextureFilter::TF_Bilinear;
			Tex->AddressX = TextureAddress::TA_Clamp;
			Tex->AddressY = TextureAddress::TA_Clamp;
			Tex->UpdateResource();
			S.Texture.Reset(Tex);

			S.Brush = FSlateBrush();
			S.Brush.DrawAs = ESlateBrushDrawType::Image;
			S.Brush.Tiling = ESlateBrushTileType::NoTile;
			S.Brush.ImageType = ESlateBrushImageType::FullColor;
			S.Brush.ImageSize = FVector2D(GAtlasW, GAtlasH);
			S.Brush.TintColor = FLinearColor::White;
			S.Brush.SetResourceObject(Tex);
		}
	}

	void DrawItemIcon(FSlateWindowElementList& Out, int32 Layer, const FGeometry& Geo, const FVector2D& Center, float Size, FName IconId, const FLinearColor& Tint, float Alpha)
	{
		if (Size <= 1.0f || Alpha <= 0.001f || Tint.A <= 0.001f)
		{
			return;
		}
		FAtlasState& S = GetAtlas();
		if (!S.bBuilt)
		{
			BuildAtlas(S);
		}
		const int32* CellPtr = S.Cells.Find(IconId);
		if (CellPtr && S.Texture.IsValid())
		{
			// One shared brush; UVRegion is copied into the draw element synchronously by MakeBox.
			const int32 Cell = *CellPtr;
			const float U0 = (static_cast<float>((Cell % GAtlasCols) * GCell) + 1.0f) / static_cast<float>(GAtlasW);
			const float V0 = (static_cast<float>((Cell / GAtlasCols) * GCell) + 1.0f) / static_cast<float>(GAtlasH);
			const float U1 = (static_cast<float>(((Cell % GAtlasCols) + 1) * GCell) - 1.0f) / static_cast<float>(GAtlasW);
			const float V1 = (static_cast<float>(((Cell / GAtlasCols) + 1) * GCell) - 1.0f) / static_cast<float>(GAtlasH);
			S.Brush.SetUVRegion(FBox2f(FVector2f(U0, V0), FVector2f(U1, V1)));

			const float Half = Size * 0.5f;
			// Stage 5.1 drill tools + Stage 5.2 component icons: the atlas cells carry their own full palette (incl. the
			// tier accents / copper, violet, cyan parts). Ignore the registry item tint for them so the colours stay vivid
			// instead of being multiplied into a muddy hue (other items keep the normal tint behaviour).
			const FString IconIdStr = IconId.ToString();
			const bool bOwnPalette = IconIdStr.StartsWith(TEXT("tool_drill_"), ESearchCase::IgnoreCase)
				|| IconIdStr.StartsWith(TEXT("comp_"), ESearchCase::IgnoreCase);
			const FLinearColor DrawTint = bOwnPalette ? FLinearColor(1.0f, 1.0f, 1.0f, Alpha) : FLinearColor(Tint.R, Tint.G, Tint.B, Tint.A * Alpha);
			FSlateDrawElement::MakeBox(Out, Layer,
				Geo.ToPaintGeometry(FVector2f(Size, Size), FSlateLayoutTransform(FVector2f(static_cast<float>(Center.X) - Half, static_cast<float>(Center.Y) - Half))),
				&S.Brush, ESlateDrawEffect::None, DrawTint);
			return;
		}

		// Fallback for unknown ids: layered primitives (slot tile + vector glyph).
		const float Half = Size * 0.5f;
		DrawRounded(Out, Layer, Geo, FVector2D(Center.X - Half, Center.Y - Half), FVector2D(Size, Size), Half * 0.38f,
			FLinearColor(ColSlotHi.R, ColSlotHi.G, ColSlotHi.B, ColSlotHi.A * Alpha), FLinearColor(1.0f, 1.0f, 1.0f, 0.10f * Alpha), FMath::Max(1.0f, Size * 0.03f));
		FLinearColor IconCol = Tint;
		IconCol.A = Alpha;
		DrawIcon(Out, Layer + 1, Geo, Center, Size * 0.62f, IconId, IconCol, FMath::Max(1.2f, Size * 0.045f));
	}

	// ------------------------------------------------------------------ accent colours for character profile presets
	int32 NumAccents()
	{
		return 6;
	}

	FLinearColor AccentForIndex(uint8 Index)
	{
		switch (Index % 6)
		{
		case 0: return FLinearColor(1.0f, 0.43f, 0.06f, 1.0f);   // orange (default)
		case 1: return FLinearColor(0.20f, 0.72f, 0.96f, 1.0f);   // cyan
		case 2: return FLinearColor(0.36f, 0.82f, 0.45f, 1.0f);   // green
		case 3: return FLinearColor(0.64f, 0.45f, 0.97f, 1.0f);   // violet
		case 4: return FLinearColor(0.93f, 0.27f, 0.27f, 1.0f);   // red
		default: return FLinearColor(0.95f, 0.78f, 0.25f, 1.0f);  // gold
		}
	}

	const TCHAR* AccentName(uint8 Index)
	{
		const bool bEn = ExoLoc::GetLanguage() == EExoLanguage::English;
		switch (Index % 6)
		{
		case 0: return bEn ? TEXT("Orange") : TEXT("Оранжевый");
		case 1: return bEn ? TEXT("Cyan") : TEXT("Голубой");
		case 2: return bEn ? TEXT("Green") : TEXT("Зелёный");
		case 3: return bEn ? TEXT("Violet") : TEXT("Фиолетовый");
		case 4: return bEn ? TEXT("Red") : TEXT("Красный");
		default: return bEn ? TEXT("Gold") : TEXT("Золотой");
		}
	}
}
