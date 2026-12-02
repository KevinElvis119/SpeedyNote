#pragma once

// ============================================================================
// ShapeRecognizer - geometric recognition of hand-drawn preset shapes
// ============================================================================
// Pure geometry, no ML: the stroke is normalised, then every candidate preset
// is fitted (similarity transform, or a shape-specific anisotropic fit for
// rectangles/ellipses) and scored by the mean distance between the drawn
// points and the fitted outline. The best candidate wins only when it is both
// good enough in absolute terms and not ambiguous with the runner-up.
//
// The result carries the final stroke points, so the caller only has to swap
// them into the in-progress VectorStroke (colour/thickness are preserved).
// ============================================================================

#include "../strokes/StrokePoint.h"

#include <QPointF>
#include <QString>
#include <QVector>

struct ShapeRecognizeParams {
    qreal maxScore = 0.075;      ///< Accept only if mean residual / diagonal <= this
    qreal minMargin = 1.25;      ///< Runner-up must be this much worse (unless near-tie)
    qreal tieEpsilon = 0.012;    ///< Absolute score gap treated as an acceptable tie
    qreal rotationSnapDeg = 15.0;///< Rotation is snapped like object rotation
    bool snapRotation = true;    ///< Disable with Shift while drawing
    int resampleCount = 64;      ///< Points used for fitting/residual
};

struct ShapeFitResult {
    bool matched = false;
    QString shapeId;             ///< One of ShapeId::* (empty when not matched)
    QString templateId;          ///< Winning template id (debugging)
    bool closed = false;         ///< Render as a closed outline (no end caps)
    bool smooth = false;         ///< Render with Catmull-Rom smoothing
    qreal score = 1.0;           ///< Normalised residual of the winning fit
    qreal rotationDeg = 0.0;     ///< Fitted rotation (after snapping)
    QVector<QPointF> points;     ///< Replacement stroke points, input coordinate space
};

class ShapeRecognizer {
public:
    /// Recognise a shape from a captured stroke (pressure is ignored).
    static ShapeFitResult recognize(const QVector<StrokePoint>& stroke,
                                    const ShapeRecognizeParams& params = ShapeRecognizeParams());

    /// Recognise a shape from plain points.
    static ShapeFitResult recognize(const QVector<QPointF>& points,
                                    const ShapeRecognizeParams& params = ShapeRecognizeParams());

    /// Per-preset scores for diagnostics/tuning, best first. Recognition itself
    /// additionally applies the acceptance and ambiguity gates.
    struct CandidateScore {
        QString shapeId;
        QString templateId;
        qreal score = 1.0;
    };
    static QVector<CandidateScore> scoreCandidates(
        const QVector<QPointF>& points,
        const ShapeRecognizeParams& params = ShapeRecognizeParams());
};
