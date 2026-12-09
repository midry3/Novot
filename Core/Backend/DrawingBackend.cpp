#include <Graphic/2D.h>
#include <Backend/Backend.h>

namespace NovotRenderer {
	void DrawLine(const Vector2D& p1, const Vector2D& p2, unsigned int color, int thickness) {
		CoreBackend::Drawing::DrawLine(
			static_cast<int>(p1.x),
			static_cast<int>(p1.y),
			static_cast<int>(p2.x),
			static_cast<int>(p2.y),
			color,
			thickness
		);
	}

	void DrawLines(const std::vector<Vector2D>& points, unsigned int color, int thickness) {
		if (points.size() < 2) return;
		for (size_t i = 0; i + 1 < points.size(); ++i) {
			DrawLine(points[i], points[i + 1], color, thickness);
		}
	}

	void DrawPolygon(const std::vector<Vector2D>& points, unsigned int color, bool fill) {
		if (points.size() < 3) return;
		if (fill) {
			CoreBackend::Drawing::DrawFilledPolygon(points.data(), points.size(), color);
			return;
		}
		for (size_t i = 0; i < points.size(); ++i) {
			const auto& current = points[i];
			const auto& next = points[(i + 1) % points.size()];
			DrawLine(current, next, color, 1);
		}
	}

	void DrawRect(const Vector2D& topLeft, const Vector2D& bottomRight, unsigned int color, bool filled) {
		DrawPolygon({ topLeft, Vector2D(bottomRight.x, topLeft.y), bottomRight, Vector2D(topLeft.x, bottomRight.y) }, color, filled);
	}

	void DrawPoint(const Vector2D& point, unsigned int color, int size) {
		CoreBackend::Drawing::DrawPoint(
			static_cast<int>(point.x),
			static_cast<int>(point.y),
			size,
			color
		);
	}

	void DrawGraphShader(
		int x, int y,
		int graphHandle,
		int transFlag,
		int pixelShaderHandle,
		float uMin, float vMin,
		float uMax, float vMax,
		float alpha)
	{
		CoreBackend::Drawing::DrawSpriteShader(
			x,
			y,
			0,
			0,
			1.0,
			1.0,
			0.0,
			graphHandle,
			transFlag,
			pixelShaderHandle,
			uMin,
			vMin,
			uMax,
			vMax,
			alpha
		);
	}

	void DrawRotaGraph3Shader(
		int x, int y,
		int cx, int cy,
		double scaleX, double scaleY,
		double angle,
		int graphHandle,
		int transFlag,
		int pixelShaderHandle,
		float uMin, float vMin,
		float uMax, float vMax,
		float alpha)
	{
		CoreBackend::Drawing::DrawSpriteShader(
			x,
			y,
			cx,
			cy,
			scaleX,
			scaleY,
			angle,
			graphHandle,
			transFlag,
			pixelShaderHandle,
			uMin,
			vMin,
			uMax,
			vMax,
			alpha
		);
	}
}
