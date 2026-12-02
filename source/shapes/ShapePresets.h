#pragma once

// ============================================================================
// ShapePresets - pre-made vector shapes for the "one-stroke shape" feature
// ============================================================================
// A preset is a set of characteristic *corner* points in a normalised unit box
// ([-1, 1] on both axes). ShapeRecognizer fits a similarity transform from
// these points to a hand-drawn stroke; the same transform is then used to build
// the replacement stroke, so a snapped shape is an ordinary VectorStroke.
//
// Shape ids are part of the on-disk format: a snapped stroke stores
// VectorStroke::shapeId, so these strings must stay stable.
// ============================================================================

#include <QPointF>
#include <QString>
#include <QVector>

/// Public shape ids (stored in VectorStroke::shapeId).
namespace ShapeId {
inline const QString Line     = QStringLiteral("line");
inline const QString Arrow    = QStringLiteral("arrow");
inline const QString Rect     = QStringLiteral("rect");
inline const QString Ellipse  = QStringLiteral("ellipse");
inline const QString Triangle = QStringLiteral("triangle");
inline const QString Diamond  = QStringLiteral("diamond");
inline const QString Hexagon  = QStringLiteral("hexagon");
inline const QString Star     = QStringLiteral("star");
} // namespace ShapeId

/**
 * @brief One drawable preset, described by its corners in unit space.
 *
 * `closed` shapes have no end points (the renderer closes the ribbon loop and
 * skips the round caps); `smooth` shapes are rendered with Catmull-Rom
 * smoothing (curve shapes), while sharp shapes keep their exact corners.
 */
struct ShapeTemplate {
    QString templateId;         ///< Unique template id (allows variants per shape)
    QString shapeId;            ///< Public shape id (one of ShapeId::*)
    bool closed = false;        ///< Closed outline
    bool smooth = false;        ///< Render with smoothing (curve shapes)
    QVector<QPointF> corners;   ///< Characteristic corner points, unit space
};

namespace ShapePresets {

/**
 * @brief All presets, in recognition-priority order.
 *
 * The order only matters as a deterministic tie-break; scores decide.
 */
const QVector<ShapeTemplate>& templates();

/// Look a template up by its template id (nullptr when unknown).
const ShapeTemplate* templateById(const QString& templateId);

/// Regular polygon inscribed in the unit circle.
QVector<QPointF> polygonOnCircle(int sides, qreal startAngleDeg);

/// N-pointed star on the unit circle (alternating outer/inner radius).
QVector<QPointF> starPolygon(int points, qreal innerRatio, qreal startAngleDeg);

/// Ellipse sampled along its boundary (used to build smooth replacement strokes).
QVector<QPointF> sampledEllipse(const QPointF& center, qreal semiX, qreal semiY,
                                qreal rotationDeg, int segments = 72);

/// Apply a similarity transform (scale -> rotate -> translate) to unit points.
QVector<QPointF> transformSimilarity(const QVector<QPointF>& unitPoints,
                                     qreal scale, qreal rotationDeg,
                                     const QPointF& translation);

/// Apply independent X/Y scales, then rotate and translate.
QVector<QPointF> transformAffine(const QVector<QPointF>& unitPoints,
                                 qreal scaleX, qreal scaleY,
                                 qreal rotationDeg,
                                 const QPointF& translation);

} // namespace ShapePresets
