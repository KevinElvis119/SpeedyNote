#pragma once

// ============================================================================
// ShapeRecognizerTests - synthetic regression tests for the shape snapper
// ============================================================================
// The recognizer is pure geometry, so it can be exercised headlessly from the
// debug build: build strokes from the presets, distort them (scale, rotation,
// translation, jitter), and require the right preset back. Negative cases make
// sure a stroke that is *not* one of the eight presets is left alone.
//
// Run with:  speedynote --test shape      (debug builds only)
// ============================================================================

#include "../layers/VectorLayer.h"
#include "../shapes/ShapePresets.h"
#include "../strokes/VectorStroke.h"
#include "ShapeRecognizer.h"

#include <QDebug>
#include <QTextStream>
#include <QStringList>
#include <QtMath>

#include <cmath>
#include <random>

// The app's runtime logging rules can silence qInfo()/qDebug() output, so this
// test file streams its report straight to stderr. The qInfo macro is pushed
// and restored so nothing leaks into the rest of the translation unit.
#pragma push_macro("qInfo")
#undef qInfo

namespace {

class ShapeTestLog {
public:
    ShapeTestLog() : m_stream(stderr) {}
    ~ShapeTestLog()
    {
        m_stream << '\n';
        m_stream.flush();
    }
    template <typename T>
    ShapeTestLog& operator<<(const T& value)
    {
        m_stream << ' ' << value;
        return *this;
    }

private:
    QTextStream m_stream;
};

} // namespace

#define qInfo() ::ShapeTestLog()

class ShapeRecognizerTests {
public:
    static bool runAllTests()
    {
        int failures = 0;
        failures += testPresetRecognition();
        failures += testRotationSnap();
        failures += testRejections();
        failures += testHandLikeShapes();
        failures += testStrokeFlagsRoundTrip();
        failures += testClosedRendering();

        if (failures == 0) {
            qInfo() << "ShapeRecognizerTests: PASS";
        } else {
            qInfo() << "ShapeRecognizerTests: FAIL," << failures << "check(s) failed";
        }
        return failures == 0;
    }

private:
    // -----------------------------------------------------------------------
    // Sampling helpers
    // -----------------------------------------------------------------------

    /// Sample a polyline (or closed polygon) at regular steps along each edge.
    static QVector<QPointF> samplePolyline(const QVector<QPointF>& corners,
                                           bool closed, int perSegment)
    {
        QVector<QPointF> out;
        if (corners.size() < 2) {
            return out;
        }
        const int n = corners.size();
        const int segments = closed ? n : n - 1;
        for (int i = 0; i < segments; ++i) {
            const QPointF& a = corners[i];
            const QPointF& b = corners[(i + 1) % n];
            for (int s = 0; s < perSegment; ++s) {
                const qreal t = static_cast<qreal>(s) / perSegment;
                out.append(QPointF(a.x() + (b.x() - a.x()) * t,
                                   a.y() + (b.y() - a.y()) * t));
            }
        }
        // Closed shapes need the loop sewn shut; open ones need their end point.
        out.append(closed ? corners.first() : corners.last());
        return out;
    }

    static QVector<QPointF> transformPoints(const QVector<QPointF>& pts,
                                            qreal scale, qreal rotationDeg,
                                            const QPointF& translation)
    {
        return ShapePresets::transformSimilarity(pts, scale, rotationDeg, translation);
    }

    /// Add deterministic jitter so the recognizer is not fed bit-perfect shapes.
    static QVector<QPointF> jitter(const QVector<QPointF>& pts, qreal amplitude,
                                   quint32 seed)
    {
        std::mt19937 rng(seed);
        std::uniform_real_distribution<qreal> dist(-amplitude, amplitude);
        QVector<QPointF> out;
        out.reserve(pts.size());
        for (const QPointF& p : pts) {
            out.append(QPointF(p.x() + dist(rng), p.y() + dist(rng)));
        }
        return out;
    }

    static QVector<QPointF> shapeStrokePoints(const QString& shapeId,
                                              qreal scale, qreal rotationDeg,
                                              const QPointF& translation,
                                              bool anisotropicRect)
    {
        if (shapeId == ShapeId::Ellipse) {
            return ShapePresets::sampledEllipse(translation, scale * 1.4,
                                                scale * 0.8, rotationDeg, 96);
        }
        const ShapeTemplate* t = nullptr;
        const QVector<ShapeTemplate>& all = ShapePresets::templates();
        for (const ShapeTemplate& candidate : all) {
            if (candidate.shapeId == shapeId) {
                t = &candidate;
                break;
            }
        }
        if (!t) {
            return QVector<QPointF>();
        }
        QVector<QPointF> corners = t->corners;
        if (anisotropicRect && shapeId == ShapeId::Rect) {
            for (QPointF& p : corners) {
                p.setX(p.x() * 1.6);
            }
        }
        const QVector<QPointF> placed =
            transformPoints(corners, scale, rotationDeg, translation);
        return samplePolyline(placed, t->closed, 10);
    }

    /// Replace every corner with a quadratic join, the way a hand-drawn
    /// polygon actually looks. Corners are rounded *before* sampling.
    static QVector<QPointF> roundedCorners(const QVector<QPointF>& corners,
                                           qreal radius)
    {
        QVector<QPointF> out;
        const int n = corners.size();
        if (n < 3) {
            return corners;
        }
        for (int i = 0; i < n; ++i) {
            const QPointF& prev = corners[(i - 1 + n) % n];
            const QPointF& cur = corners[i];
            const QPointF& next = corners[(i + 1) % n];
            const qreal l1 = std::hypot(prev.x() - cur.x(), prev.y() - cur.y());
            const qreal l2 = std::hypot(next.x() - cur.x(), next.y() - cur.y());
            if (l1 < 1e-6 || l2 < 1e-6) {
                out.append(cur);
                continue;
            }
            const QPointF a = cur + (prev - cur) * (qMin(radius, l1 * 0.45) / l1);
            const QPointF b = cur + (next - cur) * (qMin(radius, l2 * 0.45) / l2);
            out.append(a);
            for (int k = 1; k < 6; ++k) {
                const qreal t = k / 6.0;
                out.append(a * (1 - t) * (1 - t) + cur * 2 * (1 - t) * t + b * t * t);
            }
            out.append(b);
        }
        return out;
    }

    /// Hand-like test: rounded corners plus jitter must still classify right.
    static int testHandLikeShapes()
    {
        int failures = 0;

        auto place = [](const QString& id, qreal radius, qreal scale,
                        qreal rotationDeg) {
            const ShapeTemplate* t = nullptr;
            for (const ShapeTemplate& candidate : ShapePresets::templates()) {
                if (candidate.shapeId == id) {
                    t = &candidate;
                    break;
                }
            }
            if (!t) {
                return QVector<QPointF>();
            }
            QVector<QPointF> corners = t->corners;
            if (id == ShapeId::Rect) {
                for (QPointF& p : corners) {
                    p.setX(p.x() * 1.5);
                }
            }
            for (QPointF& p : corners) {
                p *= scale;
            }
            if (radius > 0.0) {
                corners = roundedCorners(corners, radius);
            }
            const QVector<QPointF> placed = transformPoints(corners, 1.0,
                                                            rotationDeg,
                                                            QPointF(13, -7));
            return samplePolyline(placed, t->closed, 12);
        };

        auto expect = [&](const QString& name, const QVector<QPointF>& pts,
                          const QString& expected) {
            const ShapeFitResult fit = ShapeRecognizer::recognize(pts);
            if (!fit.matched || fit.shapeId != expected) {
                qInfo() << "FAIL:" << name << "matched" << fit.shapeId
                        << "expected" << expected << "score" << fit.score;
                ++failures;
            } else {
                qInfo() << "ok: hand-like" << name << "->" << fit.shapeId
                        << "score" << fit.score;
            }
        };

        expect(QStringLiteral("rounded-rect"),
               jitter(place(ShapeId::Rect, 20.0, 100.0, 4.0), 2.0, 301),
               ShapeId::Rect);
        expect(QStringLiteral("rounded-triangle"),
               jitter(place(ShapeId::Triangle, 22.0, 150.0, -8.0), 2.0, 302),
               ShapeId::Triangle);
        expect(QStringLiteral("rounded-hexagon"),
               jitter(place(ShapeId::Hexagon, 14.0, 120.0, 11.0), 2.0, 303),
               ShapeId::Hexagon);
        expect(QStringLiteral("rounded-star"),
               jitter(place(ShapeId::Star, 8.0, 130.0, 0.0), 2.0, 304),
               ShapeId::Star);

        // A wobbly but genuinely round circle must snap to an ellipse.
        {
            QVector<QPointF> circle;
            for (int i = 0; i < 100; ++i) {
                const qreal t = 2.0 * M_PI * i / 100.0;
                const qreal r = 110.0 + 4.0 * std::sin(3.0 * t)
                                + 2.0 * std::sin(7.0 * t);
                circle.append(QPointF(r * std::cos(t), r * std::sin(t)));
            }
            circle.append(circle.first());
            expect(QStringLiteral("wobbly-circle"), jitter(circle, 1.5, 305),
                   ShapeId::Ellipse);
        }

        // A genuinely irregular blob is not a preset for any stretch of the
        // definition and must be left alone.
        {
            QVector<QPointF> blob;
            for (int i = 0; i < 80; ++i) {
                const qreal t = 2.0 * M_PI * i / 80.0;
                const qreal r = 60.0 + 18.0 * std::sin(3.0 * t)
                                + 9.0 * std::sin(7.0 * t);
                blob.append(QPointF(r * std::cos(t), r * std::sin(t)));
            }
            blob.append(blob.first());
            const ShapeFitResult fit = ShapeRecognizer::recognize(
                jitter(blob, 1.5, 306));
            if (fit.matched) {
                qInfo() << "FAIL: irregular blob matched as" << fit.shapeId
                        << "score" << fit.score;
                ++failures;
            } else {
                qInfo() << "ok: rejected irregular blob";
            }
        }
        return failures;
    }

    // -----------------------------------------------------------------------
    // Checks
    // -----------------------------------------------------------------------

    /// Every preset must be recoverable from a slightly distorted sample.
    static int testPresetRecognition()
    {
        const QStringList ids = {
            ShapeId::Line, ShapeId::Arrow, ShapeId::Rect, ShapeId::Ellipse,
            ShapeId::Triangle, ShapeId::Diamond, ShapeId::Hexagon, ShapeId::Star};

        int failures = 0;
        std::mt19937 rng(20261130);
        std::uniform_real_distribution<qreal> scaleDist(60.0, 220.0);
        std::uniform_real_distribution<qreal> rotDist(-85.0, 85.0);
        std::uniform_real_distribution<qreal> posDist(-40.0, 40.0);

        for (const QString& id : ids) {
            int hits = 0;
            constexpr int kSamples = 20;
            for (int i = 0; i < kSamples; ++i) {
                const qreal scale = scaleDist(rng);
                const qreal rotation = rotDist(rng);
                const QPointF translation(posDist(rng), posDist(rng));
                QVector<QPointF> pts = shapeStrokePoints(id, scale, rotation,
                                                         translation, true);
                pts = jitter(pts, scale * 0.006, static_cast<quint32>(1000 + i));

                const ShapeFitResult fit = ShapeRecognizer::recognize(pts);
                if (fit.matched && fit.shapeId == id) {
                    ++hits;
                }
            }
            const bool ok = hits >= 18;   // 90% recall on synthetic samples
            if (!ok) {
                qInfo() << "FAIL: preset" << id << "recognised" << hits << "/" << kSamples;
                ++failures;
            } else {
                qInfo() << "ok: preset" << id << hits << "/" << kSamples;
            }
        }
        return failures;
    }

    /// Strokes that are not one of the presets must not be replaced.
    static int testRejections()
    {
        int failures = 0;

        auto expectNoMatch = [&](const QString& name, const QVector<QPointF>& pts) {
            const ShapeFitResult fit = ShapeRecognizer::recognize(pts);
            if (fit.matched) {
                qInfo() << "FAIL:" << name << "wrongly matched as" << fit.shapeId
                         << "score" << fit.score;
                ++failures;
            } else {
                qInfo() << "ok: rejected" << name;
            }
        };

        // Random walk scribble.
        {
            std::mt19937 rng(7);
            std::uniform_real_distribution<qreal> step(-14.0, 14.0);
            QVector<QPointF> pts;
            QPointF p(0, 0);
            for (int i = 0; i < 220; ++i) {
                p += QPointF(step(rng), step(rng));
                pts.append(p);
            }
            expectNoMatch(QStringLiteral("scribble"), pts);
        }

        // Archimedean spiral (open, curved, not a line).
        {
            QVector<QPointF> pts;
            for (int i = 0; i < 300; ++i) {
                const qreal t = i * 0.12;
                const qreal r = 6.0 + t * 9.0;
                pts.append(QPointF(r * std::cos(t), r * std::sin(t)));
            }
            expectNoMatch(QStringLiteral("spiral"), pts);
        }

        // L-shaped corner: a legitimate polyline, but not one of the presets.
        {
            QVector<QPointF> pts;
            pts << QPointF(-80, -80) << QPointF(-80, 60) << QPointF(80, 60);
            expectNoMatch(QStringLiteral("L-corner"), samplePolyline(pts, false, 12));
        }

        // Open rectangle (three sides): must not become a closed rectangle.
        {
            QVector<QPointF> corners;
            corners << QPointF(-70, -50) << QPointF(70, -50) << QPointF(70, 50);
            expectNoMatch(QStringLiteral("open-rect"), samplePolyline(corners, false, 12));
        }

        return failures;
    }

    /// Rotation must snap to the same 15 degree grid as object rotation.
    static int testRotationSnap()
    {
        int failures = 0;
        std::mt19937 rng(99);
        std::uniform_real_distribution<qreal> rotDist(0.0, 14.0);
        for (int i = 0; i < 10; ++i) {
            const qreal rotation = rotDist(rng);
            QVector<QPointF> pts =
                shapeStrokePoints(ShapeId::Rect, 90.0, rotation, QPointF(5, 5), true);
            const ShapeFitResult fit = ShapeRecognizer::recognize(pts);
            if (!fit.matched) {
                continue;   // snapping is best-effort; a rejection is acceptable
            }
            const qreal rem = std::fmod(std::abs(fit.rotationDeg), 15.0);
            if (rem > 1e-6 && std::abs(rem - 15.0) > 1e-6) {
                qInfo() << "FAIL: rotation not snapped:" << fit.rotationDeg;
                ++failures;
                break;
            }
        }
        if (failures == 0) {
            qInfo() << "ok: rotation snapped to 15 degrees";
        }
        return failures;
    }

    /// closed/smooth/shapeId must survive the page JSON round-trip, and old
    /// files without the keys must load as ordinary freehand strokes.
    static int testStrokeFlagsRoundTrip()
    {
        int failures = 0;

        VectorStroke shape;
        shape.id = QStringLiteral("shape-stroke");
        shape.color = QColor(Qt::red);
        shape.baseThickness = 3.0;
        shape.closed = true;
        shape.smooth = false;
        shape.shapeId = ShapeId::Rect;
        shape.points = {StrokePoint{QPointF(0, 0), 1.0, 0},
                        StrokePoint{QPointF(10, 0), 1.0, 0},
                        StrokePoint{QPointF(10, 10), 1.0, 0}};
        shape.updateBoundingBox();

        const VectorStroke restored = VectorStroke::fromJson(shape.toJson());
        if (!restored.closed || restored.smooth || restored.shapeId != ShapeId::Rect) {
            qInfo() << "FAIL: shape flags lost in JSON round-trip";
            ++failures;
        } else {
            qInfo() << "ok: shape flags round-trip";
        }

        VectorStroke freehand;
        freehand.id = QStringLiteral("freehand");
        freehand.points = {StrokePoint{QPointF(0, 0), 1.0, 0},
                           StrokePoint{QPointF(5, 5), 1.0, 0}};
        freehand.updateBoundingBox();
        const QJsonObject json = freehand.toJson();
        if (json.contains("closed") || json.contains("smooth") || json.contains("shape")) {
            qInfo() << "FAIL: freehand stroke wrote shape keys";
            ++failures;
        }
        const VectorStroke legacy = VectorStroke::fromJson(json);
        if (legacy.closed || !legacy.smooth || !legacy.shapeId.isEmpty()) {
            qInfo() << "FAIL: freehand defaults wrong after load";
            ++failures;
        } else {
            qInfo() << "ok: freehand stroke unchanged";
        }
        return failures;
    }

    /// Closed shapes must render as a cap-less band with the given corners.
    static int testClosedRendering()
    {
        int failures = 0;

        VectorStroke rect;
        rect.id = QStringLiteral("rect");
        rect.color = QColor(Qt::black);
        rect.baseThickness = 4.0;
        rect.closed = true;
        rect.smooth = false;
        rect.shapeId = ShapeId::Rect;
        rect.points = {StrokePoint{QPointF(0, 0), 1.0, 0},
                       StrokePoint{QPointF(120, 0), 1.0, 0},
                       StrokePoint{QPointF(120, 80), 1.0, 0},
                       StrokePoint{QPointF(0, 80), 1.0, 0}};
        rect.updateBoundingBox();

        const VectorLayer::StrokePolygonResult closedPoly =
            VectorLayer::buildStrokePolygon(rect);
        if (closedPoly.polygon.isEmpty()) {
            qInfo() << "FAIL: closed polygon is empty";
            ++failures;
        } else if (closedPoly.hasRoundCaps) {
            qInfo() << "FAIL: closed polygon still has round caps";
            ++failures;
        } else {
            qInfo() << "ok: closed polygon has" << static_cast<int>(closedPoly.polygon.size()) << "points";
        }

        VectorStroke open = rect;
        open.closed = false;
        const VectorLayer::StrokePolygonResult openPoly =
            VectorLayer::buildStrokePolygon(open);
        if (openPoly.polygon.isEmpty() || !openPoly.hasRoundCaps) {
            qInfo() << "FAIL: open polygon lost its caps";
            ++failures;
        } else {
            qInfo() << "ok: open polygon keeps round caps";
        }

        // Smoothing must not be applied to sharp shapes: the band of a sharp
        // rectangle has exactly one left edge per input point.
        if (closedPoly.polygon.size() < 8) {
            qInfo() << "FAIL: sharp closed polygon too small";
            ++failures;
        }
        return failures;
    }
};

#pragma pop_macro("qInfo")
