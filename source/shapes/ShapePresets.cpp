#include "ShapePresets.h"

#include <QtMath>

namespace {

constexpr qreal kPi = 3.14159265358979323846;

QPointF polar(qreal radius, qreal angleRad)
{
    return QPointF(radius * qCos(angleRad), radius * qSin(angleRad));
}

QVector<ShapeTemplate> buildTemplates()
{
    QVector<ShapeTemplate> list;

    // --- Line ---------------------------------------------------------------
    {
        ShapeTemplate t;
        t.templateId = QStringLiteral("line");
        t.shapeId = ShapeId::Line;
        t.closed = false;
        t.smooth = false;
        t.corners = {QPointF(-1, 0), QPointF(1, 0)};
        list.append(t);
    }

    // --- Arrow --------------------------------------------------------------
    // Single-stroke arrow: shaft towards the tip, then the head is retraced
    // (tip -> barb -> tip -> barb). Retracing is the only way to draw both
    // barbs without lifting the pen, so this is the canonical geometry.
    {
        ShapeTemplate t;
        t.templateId = QStringLiteral("arrow");
        t.shapeId = ShapeId::Arrow;
        t.closed = false;
        t.smooth = false;
        t.corners = {QPointF(-1, 0), QPointF(1, 0),
                     QPointF(0.5, 0.34), QPointF(1, 0),
                     QPointF(0.5, -0.34)};
        list.append(t);
    }

    // --- Rectangle ----------------------------------------------------------
    {
        ShapeTemplate t;
        t.templateId = QStringLiteral("rect");
        t.shapeId = ShapeId::Rect;
        t.closed = true;
        t.smooth = false;
        t.corners = {QPointF(-1, -1), QPointF(1, -1),
                     QPointF(1, 1), QPointF(-1, 1)};
        list.append(t);
    }

    // --- Ellipse ------------------------------------------------------------
    // The recognizer and the stroke builder both treat this parametrically;
    // the corner list is only the unit-space boundary used by generic helpers.
    {
        ShapeTemplate t;
        t.templateId = QStringLiteral("ellipse");
        t.shapeId = ShapeId::Ellipse;
        t.closed = true;
        t.smooth = true;
        t.corners = ShapePresets::polygonOnCircle(72, 0.0);
        list.append(t);
    }

    // --- Triangle -----------------------------------------------------------
    {
        ShapeTemplate t;
        t.templateId = QStringLiteral("triangle");
        t.shapeId = ShapeId::Triangle;
        t.closed = true;
        t.smooth = false;
        t.corners = ShapePresets::polygonOnCircle(3, -90.0);   // apex up
        list.append(t);
    }

    // --- Diamond ------------------------------------------------------------
    {
        ShapeTemplate t;
        t.templateId = QStringLiteral("diamond");
        t.shapeId = ShapeId::Diamond;
        t.closed = true;
        t.smooth = false;
        t.corners = {QPointF(0, -1), QPointF(1, 0),
                     QPointF(0, 1), QPointF(-1, 0)};
        list.append(t);
    }

    // --- Hexagon ------------------------------------------------------------
    {
        ShapeTemplate t;
        t.templateId = QStringLiteral("hexagon");
        t.shapeId = ShapeId::Hexagon;
        t.closed = true;
        t.smooth = false;
        t.corners = ShapePresets::polygonOnCircle(6, -90.0);
        list.append(t);
    }

    // --- Star ---------------------------------------------------------------
    {
        ShapeTemplate t;
        t.templateId = QStringLiteral("star");
        t.shapeId = ShapeId::Star;
        t.closed = true;
        t.smooth = false;
        t.corners = ShapePresets::starPolygon(5, 0.382, -90.0);   // point up
        list.append(t);
    }

    return list;
}

} // namespace

namespace ShapePresets {

const QVector<ShapeTemplate>& templates()
{
    static const QVector<ShapeTemplate> kTemplates = buildTemplates();
    return kTemplates;
}

const ShapeTemplate* templateById(const QString& templateId)
{
    const QVector<ShapeTemplate>& all = templates();
    for (const ShapeTemplate& t : all) {
        if (t.templateId == templateId) {
            return &t;
        }
    }
    return nullptr;
}

QVector<QPointF> polygonOnCircle(int sides, qreal startAngleDeg)
{
    QVector<QPointF> out;
    if (sides < 3) {
        return out;
    }
    out.reserve(sides);
    const qreal startRad = qDegreesToRadians(startAngleDeg);
    const qreal stepRad = 2.0 * kPi / sides;
    for (int i = 0; i < sides; ++i) {
        out.append(polar(1.0, startRad + stepRad * i));
    }
    return out;
}

QVector<QPointF> starPolygon(int points, qreal innerRatio, qreal startAngleDeg)
{
    QVector<QPointF> out;
    if (points < 3) {
        return out;
    }
    innerRatio = qBound(0.05, innerRatio, 0.95);
    out.reserve(points * 2);
    const qreal startRad = qDegreesToRadians(startAngleDeg);
    const qreal stepRad = kPi / points;
    for (int i = 0; i < points * 2; ++i) {
        const qreal radius = (i % 2 == 0) ? 1.0 : innerRatio;
        out.append(polar(radius, startRad + stepRad * i));
    }
    return out;
}

QVector<QPointF> sampledEllipse(const QPointF& center, qreal semiX, qreal semiY,
                                qreal rotationDeg, int segments)
{
    QVector<QPointF> out;
    if (semiX <= 0.0 || semiY <= 0.0 || segments < 8) {
        return out;
    }
    out.reserve(segments);
    const qreal rotRad = qDegreesToRadians(rotationDeg);
    const qreal c = qCos(rotRad);
    const qreal s = qSin(rotRad);
    for (int i = 0; i < segments; ++i) {
        const qreal angle = 2.0 * kPi * i / segments;
        const qreal x = semiX * qCos(angle);
        const qreal y = semiY * qSin(angle);
        out.append(QPointF(center.x() + x * c - y * s,
                           center.y() + x * s + y * c));
    }
    return out;
}

QVector<QPointF> transformSimilarity(const QVector<QPointF>& unitPoints,
                                     qreal scale, qreal rotationDeg,
                                     const QPointF& translation)
{
    QVector<QPointF> out;
    out.reserve(unitPoints.size());
    const qreal rotRad = qDegreesToRadians(rotationDeg);
    const qreal c = qCos(rotRad);
    const qreal s = qSin(rotRad);
    for (const QPointF& p : unitPoints) {
        const qreal x = p.x() * scale;
        const qreal y = p.y() * scale;
        out.append(QPointF(translation.x() + x * c - y * s,
                           translation.y() + x * s + y * c));
    }
    return out;
}

QVector<QPointF> transformAffine(const QVector<QPointF>& unitPoints,
                                 qreal scaleX, qreal scaleY,
                                 qreal rotationDeg,
                                 const QPointF& translation)
{
    QVector<QPointF> out;
    out.reserve(unitPoints.size());
    const qreal rotRad = qDegreesToRadians(rotationDeg);
    const qreal c = qCos(rotRad);
    const qreal s = qSin(rotRad);
    for (const QPointF& p : unitPoints) {
        const qreal x = p.x() * scaleX;
        const qreal y = p.y() * scaleY;
        out.append(QPointF(translation.x() + x * c - y * s,
                           translation.y() + x * s + y * c));
    }
    return out;
}

} // namespace ShapePresets
