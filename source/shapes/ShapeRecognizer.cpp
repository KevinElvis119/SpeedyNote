#include "ShapeRecognizer.h"
#include "ShapePresets.h"

#include <QRectF>
#include <QtMath>

#include <algorithm>
#include <cmath>
#include <limits>

namespace {

constexpr qreal kPi = 3.14159265358979323846;
constexpr qreal kEps = 1e-9;

// ---------------------------------------------------------------------------
// Small geometry helpers
// ---------------------------------------------------------------------------

qreal pointDistance(const QPointF& a, const QPointF& b)
{
    const qreal dx = a.x() - b.x();
    const qreal dy = a.y() - b.y();
    return std::sqrt(dx * dx + dy * dy);
}

qreal pointSegmentDistance(const QPointF& p, const QPointF& a, const QPointF& b)
{
    const qreal vx = b.x() - a.x();
    const qreal vy = b.y() - a.y();
    const qreal len2 = vx * vx + vy * vy;
    if (len2 < kEps) {
        return pointDistance(p, a);
    }
    qreal t = ((p.x() - a.x()) * vx + (p.y() - a.y()) * vy) / len2;
    t = qBound<qreal>(0.0, t, 1.0);
    return pointDistance(p, QPointF(a.x() + t * vx, a.y() + t * vy));
}

QPointF rotatePoint(const QPointF& p, qreal angleRad)
{
    const qreal c = std::cos(angleRad);
    const qreal s = std::sin(angleRad);
    return QPointF(p.x() * c - p.y() * s, p.x() * s + p.y() * c);
}

qreal snapAngleDeg(qreal deg, qreal step)
{
    if (step <= 0.0) {
        return deg;
    }
    return std::round(deg / step) * step;
}

QRectF boundsOf(const QVector<QPointF>& pts)
{
    if (pts.isEmpty()) {
        return QRectF();
    }
    qreal minX = pts.first().x(), maxX = minX;
    qreal minY = pts.first().y(), maxY = minY;
    for (const QPointF& p : pts) {
        minX = qMin(minX, p.x());
        maxX = qMax(maxX, p.x());
        minY = qMin(minY, p.y());
        maxY = qMax(maxY, p.y());
    }
    return QRectF(minX, minY, maxX - minX, maxY - minY);
}

qreal diagonalOf(const QRectF& r)
{
    return std::sqrt(r.width() * r.width() + r.height() * r.height());
}

// ---------------------------------------------------------------------------
// Resampling by arc length
// ---------------------------------------------------------------------------

QVector<QPointF> resampleOpen(const QVector<QPointF>& pts, int count)
{
    QVector<QPointF> out;
    if (pts.size() < 2 || count < 2) {
        return out;
    }
    QVector<qreal> acc(pts.size(), 0.0);
    for (int i = 1; i < pts.size(); ++i) {
        acc[i] = acc[i - 1] + pointDistance(pts[i - 1], pts[i]);
    }
    const qreal total = acc.last();
    if (total < kEps) {
        return out;
    }
    out.reserve(count);
    int seg = 0;
    for (int i = 0; i < count; ++i) {
        const qreal target = total * i / (count - 1);
        while (seg < pts.size() - 2 && acc[seg + 1] < target) {
            ++seg;
        }
        const qreal segLen = acc[seg + 1] - acc[seg];
        const qreal t = segLen < kEps ? 0.0 : (target - acc[seg]) / segLen;
        const QPointF& a = pts[seg];
        const QPointF& b = pts[seg + 1];
        out.append(QPointF(a.x() + (b.x() - a.x()) * t,
                           a.y() + (b.y() - a.y()) * t));
    }
    return out;
}

QVector<QPointF> resampleClosed(const QVector<QPointF>& pts, int count)
{
    QVector<QPointF> out;
    if (pts.size() < 3 || count < 4) {
        return out;
    }
    // Close the loop explicitly so the last segment wraps to the first point.
    QVector<QPointF> loop = pts;
    loop.append(pts.first());
    loop = resampleOpen(loop, count + 1);
    if (loop.size() != count + 1) {
        return out;
    }
    // Drop the duplicated end point: indexes 0..count-1 are one full turn.
    out.reserve(count);
    for (int i = 0; i < count; ++i) {
        out.append(loop[i]);
    }
    return out;
}

// ---------------------------------------------------------------------------
// Ramer-Douglas-Peucker corner extraction
// ---------------------------------------------------------------------------

void rdpRecurse(const QVector<QPointF>& pts, int first, int last, qreal tol,
                QVector<char>& keep)
{
    if (last <= first + 1) {
        return;
    }
    qreal maxDist = -1.0;
    int maxIndex = -1;
    for (int i = first + 1; i < last; ++i) {
        const qreal d = pointSegmentDistance(pts[i], pts[first], pts[last]);
        if (d > maxDist) {
            maxDist = d;
            maxIndex = i;
        }
    }
    if (maxDist > tol && maxIndex > 0) {
        keep[maxIndex] = 1;
        rdpRecurse(pts, first, maxIndex, tol, keep);
        rdpRecurse(pts, maxIndex, last, tol, keep);
    }
}

QVector<QPointF> rdp(const QVector<QPointF>& pts, qreal tol)
{
    QVector<QPointF> out;
    if (pts.size() < 3) {
        return pts;
    }
    QVector<char> keep(pts.size(), 0);
    keep.first() = 1;
    keep.last() = 1;
    rdpRecurse(pts, 0, pts.size() - 1, tol, keep);
    for (int i = 0; i < pts.size(); ++i) {
        if (keep[i]) {
            out.append(pts[i]);
        }
    }
    return out;
}

qreal turnAngleDeg(const QPointF& prev, const QPointF& cur, const QPointF& next)
{
    const QPointF v1 = cur - prev;
    const QPointF v2 = next - cur;
    const qreal l1 = std::hypot(v1.x(), v1.y());
    const qreal l2 = std::hypot(v2.x(), v2.y());
    if (l1 < kEps || l2 < kEps) {
        return 0.0;
    }
    qreal dot = (v1.x() * v2.x() + v1.y() * v2.y()) / (l1 * l2);
    dot = qBound<qreal>(-1.0, dot, 1.0);
    return qRadiansToDegrees(std::acos(dot));
}

/// Count corners that turn sharply, ignoring the arbitrary start point of a
/// closed stroke (it usually lands in the middle of an edge).
int countSharpCorners(const QVector<QPointF>& raw, bool closed, qreal diag,
                      qreal rdpToleranceRatio)
{
    if (raw.size() < 3) {
        return raw.size();
    }
    const qreal tol = rdpToleranceRatio * diag;
    constexpr qreal kSharpTurnDeg = 30.0;

    if (!closed) {
        // End points always count as corners for open shapes.
        return rdp(raw, tol).size();
    }

    QVector<QPointF> loop = raw;
    loop.append(raw.first());
    QVector<QPointF> corners = rdp(loop, tol);
    if (corners.size() > 1) {
        corners.removeLast();       // duplicated start point
    }
    const int n = corners.size();
    if (n < 3) {
        return n;
    }
    int sharp = 0;
    for (int i = 0; i < n; ++i) {
        const QPointF& prev = corners[(i - 1 + n) % n];
        const QPointF& cur = corners[i];
        const QPointF& next = corners[(i + 1) % n];
        if (turnAngleDeg(prev, cur, next) >= kSharpTurnDeg) {
            ++sharp;
        }
    }
    return sharp;
}

// ---------------------------------------------------------------------------
// Prepared stroke
// ---------------------------------------------------------------------------

struct Prepared {
    QVector<QPointF> raw;
    QVector<QPointF> sampled;
    bool closed = false;
    qreal diag = 1.0;
    QPointF centroid;
    int sharpCorners = 0;
};

bool prepareStroke(const QVector<QPointF>& input, int resampleCount, Prepared& out)
{
    out.raw.clear();
    out.raw.reserve(input.size());
    for (const QPointF& p : input) {
        if (!std::isfinite(p.x()) || !std::isfinite(p.y())) {
            continue;
        }
        if (!out.raw.isEmpty() && pointDistance(out.raw.last(), p) < 1e-6) {
            continue;
        }
        out.raw.append(p);
    }
    if (out.raw.size() < 3) {
        return false;
    }
    const QRectF bounds = boundsOf(out.raw);
    out.diag = diagonalOf(bounds);
    if (out.diag < kEps) {
        return false;
    }
    out.centroid = QPointF(0, 0);
    for (const QPointF& p : out.raw) {
        out.centroid += p;
    }
    out.centroid /= static_cast<qreal>(out.raw.size());

    const qreal gap = pointDistance(out.raw.first(), out.raw.last());
    out.closed = out.raw.size() >= 8 && (gap / out.diag) < 0.15;

    out.sampled = out.closed ? resampleClosed(out.raw, resampleCount)
                             : resampleOpen(out.raw, resampleCount);
    if (out.sampled.size() != resampleCount) {
        return false;
    }
    out.sharpCorners = countSharpCorners(out.raw, out.closed, out.diag, 0.03);
    return true;
}

// ---------------------------------------------------------------------------
// Similarity fitting
// ---------------------------------------------------------------------------

struct Similarity {
    qreal scale = 1.0;
    qreal angleRad = 0.0;
    QPointF translation;
    bool ok = false;
};

/// Fit P_i ~= s * R(theta) * Q_i + t. With useFixedAngle, theta is held at
/// fixedAngleRad and only scale/translation are solved for.
///
/// A NaN sentinel must not be used here: this file is compiled with the
/// project's -ffast-math, under which isnan() is assumed to be false.
Similarity fitSimilarity(const QVector<QPointF>& P, const QVector<QPointF>& Q,
                         bool useFixedAngle, qreal fixedAngleRad)
{
    Similarity fit;
    if (P.size() != Q.size() || P.size() < 2) {
        return fit;
    }
    QPointF cP(0, 0), cQ(0, 0);
    for (int i = 0; i < P.size(); ++i) {
        cP += P[i];
        cQ += Q[i];
    }
    const qreal invN = 1.0 / static_cast<qreal>(P.size());
    cP *= invN;
    cQ *= invN;

    qreal sumQQ = 0.0;
    qreal dot = 0.0;
    qreal cross = 0.0;
    for (int i = 0; i < P.size(); ++i) {
        const QPointF q = Q[i] - cQ;
        const QPointF p = P[i] - cP;
        sumQQ += q.x() * q.x() + q.y() * q.y();
        dot += q.x() * p.x() + q.y() * p.y();
        cross += q.x() * p.y() - q.y() * p.x();
    }
    if (sumQQ < kEps) {
        return fit;
    }

    const qreal angle = useFixedAngle ? fixedAngleRad : std::atan2(cross, dot);
    const qreal c = std::cos(angle);
    const qreal s = std::sin(angle);
    qreal num = 0.0;
    for (int i = 0; i < P.size(); ++i) {
        const QPointF q = Q[i] - cQ;
        const QPointF p = P[i] - cP;
        const qreal rx = q.x() * c - q.y() * s;
        const qreal ry = q.x() * s + q.y() * c;
        num += rx * p.x() + ry * p.y();
    }
    const qreal scale = num / sumQQ;
    if (!std::isfinite(scale) || scale <= 0.0) {
        return fit;
    }

    const QPointF rotatedCenter = rotatePoint(cQ, angle) * scale;
    fit.scale = scale;
    fit.angleRad = angle;
    fit.translation = cP - rotatedCenter;
    fit.ok = true;
    return fit;
}

/// Transform unit-space points with the fitted similarity.
QVector<QPointF> applySimilarity(const QVector<QPointF>& unit,
                                 const Similarity& fit)
{
    QVector<QPointF> out;
    out.reserve(unit.size());
    const qreal c = std::cos(fit.angleRad);
    const qreal s = std::sin(fit.angleRad);
    for (const QPointF& p : unit) {
        const qreal x = p.x() * fit.scale;
        const qreal y = p.y() * fit.scale;
        out.append(QPointF(fit.translation.x() + x * c - y * s,
                           fit.translation.y() + x * s + y * c));
    }
    return out;
}

/// Distance statistics from sampled stroke points to a polyline.
///
/// The mean alone hides the difference between, say, a circle and a hexagon
/// that encloses it: the hexagon is close to the circle on average even though
/// six whole arcs are off by a corner's worth. The 90th percentile keeps that
/// discrimination while staying robust against a little jitter.
struct OutlineStats {
    qreal mean = std::numeric_limits<qreal>::infinity();
    qreal p90 = std::numeric_limits<qreal>::infinity();
};

OutlineStats outlineStats(const QVector<QPointF>& points,
                          const QVector<QPointF>& polyline,
                          bool closed)
{
    OutlineStats stats;
    if (polyline.size() < 2 || points.isEmpty()) {
        return stats;
    }
    const int segmentCount = closed ? polyline.size() : polyline.size() - 1;
    QVector<qreal> distances;
    distances.reserve(points.size());
    for (const QPointF& p : points) {
        qreal best = std::numeric_limits<qreal>::infinity();
        for (int i = 0; i < segmentCount; ++i) {
            const QPointF& a = polyline[i];
            const QPointF& b = polyline[(i + 1) % polyline.size()];
            best = qMin(best, pointSegmentDistance(p, a, b));
        }
        distances.append(best);
    }
    qreal sum = 0.0;
    for (qreal d : distances) {
        sum += d;
    }
    stats.mean = sum / distances.size();
    std::sort(distances.begin(), distances.end());
    const int index = qBound(0, static_cast<int>(qCeil(0.9 * distances.size())) - 1,
                             distances.size() - 1);
    stats.p90 = distances[index];
    return stats;
}

/// Combined score: mostly the typical error, partly the worst tenth.
qreal scoreFromStats(const OutlineStats& stats, qreal diag)
{
    return (0.6 * stats.mean + 0.4 * stats.p90) / diag;
}

// ---------------------------------------------------------------------------
// Candidates
// ---------------------------------------------------------------------------

struct Candidate {
    QString shapeId;
    QString templateId;
    bool closed = false;
    bool smooth = false;
    qreal score = std::numeric_limits<qreal>::infinity();
    qreal rotationDeg = 0.0;
    QVector<QPointF> points;
};

void addCandidate(QVector<Candidate>& candidates, const Candidate& c)
{
    if (std::isfinite(c.score) && !c.points.isEmpty()) {
        candidates.append(c);
    }
}

/// Axis of maximum variance (PCA), in radians.
qreal principalAngleRad(const Prepared& s)
{
    qreal sxx = 0.0, syy = 0.0, sxy = 0.0;
    for (const QPointF& p : s.raw) {
        const qreal dx = p.x() - s.centroid.x();
        const qreal dy = p.y() - s.centroid.y();
        sxx += dx * dx;
        syy += dy * dy;
        sxy += dx * dy;
    }
    if (sxx + syy < kEps) {
        return 0.0;
    }
    return 0.5 * std::atan2(2.0 * sxy, sxx - syy);
}

void addLineCandidate(const Prepared& s, const ShapeRecognizeParams& params,
                      QVector<Candidate>& candidates)
{
    if (s.closed || s.sharpCorners > 3) {
        return;
    }
    // Classify with the best-fitting angle; snapping is only for the final
    // geometry, so a line drawn at 7 degrees is still compared as a line.
    const qreal optimalDeg = qRadiansToDegrees(principalAngleRad(s));
    const qreal optimalRad = qDegreesToRadians(optimalDeg);
    const QPointF dir(std::cos(optimalRad), std::sin(optimalRad));
    qreal minT = std::numeric_limits<qreal>::infinity();
    qreal maxT = -minT;
    for (const QPointF& p : s.sampled) {
        const qreal t = (p.x() - s.centroid.x()) * dir.x()
                        + (p.y() - s.centroid.y()) * dir.y();
        minT = qMin(minT, t);
        maxT = qMax(maxT, t);
    }
    const qreal length = maxT - minT;
    if (length < 0.55 * s.diag) {
        return;     // A bent stroke has a short principal extent: not a line.
    }
    const QPointF bestA = s.centroid + dir * minT;
    const QPointF bestB = s.centroid + dir * maxT;

    qreal finalDeg = optimalDeg;
    QVector<QPointF> finalPoints = {bestA, bestB};
    if (params.snapRotation) {
        finalDeg = snapAngleDeg(optimalDeg, params.rotationSnapDeg);
        if (!qFuzzyCompare(finalDeg, optimalDeg)) {
            const qreal snappedRad = qDegreesToRadians(finalDeg);
            const QPointF snapDir(std::cos(snappedRad), std::sin(snappedRad));
            qreal sMinT = std::numeric_limits<qreal>::infinity();
            qreal sMaxT = -sMinT;
            for (const QPointF& p : s.sampled) {
                const qreal t = (p.x() - s.centroid.x()) * snapDir.x()
                                + (p.y() - s.centroid.y()) * snapDir.y();
                sMinT = qMin(sMinT, t);
                sMaxT = qMax(sMaxT, t);
            }
            finalPoints = {s.centroid + snapDir * sMinT,
                           s.centroid + snapDir * sMaxT};
        }
    }

    Candidate c;
    c.shapeId = ShapeId::Line;
    c.templateId = QStringLiteral("line");
    c.closed = false;
    c.smooth = false;
    c.rotationDeg = finalDeg;
    c.points = finalPoints;
    c.score = scoreFromStats(outlineStats(s.sampled, QVector<QPointF>{bestA, bestB}, false), s.diag);
    addCandidate(candidates, c);
}

/// Half extents and centre of the tightly wrapped box at a fixed angle.
bool orientedBoxAtAngle(const Prepared& s, qreal angleDeg,
                        qreal& halfX, qreal& halfY, QPointF& center)
{
    const qreal angleRad = qDegreesToRadians(angleDeg);
    qreal minX = std::numeric_limits<qreal>::infinity();
    qreal maxX = -minX;
    qreal minY = minX;
    qreal maxY = -minX;
    for (const QPointF& p : s.raw) {
        const QPointF local = rotatePoint(p - s.centroid, -angleRad);
        minX = qMin(minX, local.x());
        maxX = qMax(maxX, local.x());
        minY = qMin(minY, local.y());
        maxY = qMax(maxY, local.y());
    }
    halfX = (maxX - minX) * 0.5;
    halfY = (maxY - minY) * 0.5;
    if (halfX < kEps || halfY < kEps) {
        return false;
    }
    const QPointF localCenter((minX + maxX) * 0.5, (minY + maxY) * 0.5);
    center = s.centroid + rotatePoint(localCenter, angleRad);
    return true;
}

/// Unit-space corners of the box described by halfX/halfY at angleDeg.
QVector<QPointF> orientedBoxCorners(qreal halfX, qreal halfY,
                                    qreal angleDeg, const QPointF& center)
{
    const QVector<QPointF> unit = {
        QPointF(-halfX, -halfY), QPointF(halfX, -halfY),
        QPointF(halfX, halfY), QPointF(-halfX, halfY)};
    return ShapePresets::transformSimilarity(unit, 1.0, angleDeg, center);
}

void addRectCandidate(const Prepared& s, const ShapeRecognizeParams& params,
                      QVector<Candidate>& candidates)
{
    if (!s.closed) {
        return;
    }
    // Rounded hand-drawn corners can add or merge a detected corner, so the
    // corner count only nudges the score instead of rejecting the fit.
    const qreal cornerPenalty =
        0.006 * qMax<int>(0, qAbs(s.sharpCorners - 4) - 1);
    // Score the rectangle at its own best angle: a rectangle drawn slightly
    // off-axis must still beat the ellipse fit before the final rotation is
    // snapped to the neat 15 degree grid.
    const qreal optimalDeg = qRadiansToDegrees(principalAngleRad(s));
    qreal halfX = 0.0, halfY = 0.0;
    QPointF center;
    if (!orientedBoxAtAngle(s, optimalDeg, halfX, halfY, center)) {
        return;
    }
    const QVector<QPointF> optimalCorners =
        orientedBoxCorners(halfX, halfY, optimalDeg, center);
    const qreal score = scoreFromStats(
                            outlineStats(s.sampled, optimalCorners, true), s.diag)
                        + cornerPenalty;

    qreal finalDeg = optimalDeg;
    QVector<QPointF> finalCorners = optimalCorners;
    if (params.snapRotation) {
        finalDeg = snapAngleDeg(optimalDeg, params.rotationSnapDeg);
        if (!qFuzzyCompare(finalDeg, optimalDeg)) {
            qreal snappedX = 0.0, snappedY = 0.0;
            QPointF snappedCenter;
            if (orientedBoxAtAngle(s, finalDeg, snappedX, snappedY, snappedCenter)) {
                finalCorners = orientedBoxCorners(snappedX, snappedY,
                                                  finalDeg, snappedCenter);
            } else {
                finalDeg = optimalDeg;
            }
        }
    }

    Candidate c;
    c.shapeId = ShapeId::Rect;
    c.templateId = QStringLiteral("rect");
    c.closed = true;
    c.smooth = false;
    c.rotationDeg = finalDeg;
    c.points = finalCorners;
    c.score = score;
    addCandidate(candidates, c);
}

/// Relative standard deviation of the radius of the points around a fitted
/// ellipse (1.0 = exactly on the outline). Smooth closed curves score low;
/// wobbling blobs and boxy outlines score high, which keeps them from being
/// accepted as ellipses just because an ellipse can enclose them.
qreal ellipseRoughness(const Prepared& s, const QPointF& center,
                       qreal halfX, qreal halfY, qreal rotationDeg)
{
    if (halfX < kEps || halfY < kEps) {
        return 1.0;
    }
    const qreal angleRad = qDegreesToRadians(rotationDeg);
    qreal sum = 0.0;
    qreal sumSq = 0.0;
    int count = 0;
    for (const QPointF& p : s.raw) {
        const QPointF local = rotatePoint(p - center, -angleRad);
        const qreal u = local.x() / halfX;
        const qreal v = local.y() / halfY;
        const qreal rho = std::sqrt(u * u + v * v);
        if (!std::isfinite(rho)) {
            continue;
        }
        sum += rho;
        sumSq += rho * rho;
        ++count;
    }
    if (count < 3) {
        return 1.0;
    }
    const qreal mean = sum / count;
    if (mean < kEps) {
        return 1.0;
    }
    const qreal variance = qMax<qreal>(0.0, sumSq / count - mean * mean);
    return std::sqrt(variance) / mean;
}

void addEllipseCandidate(const Prepared& s, const ShapeRecognizeParams& params,
                         QVector<Candidate>& candidates)
{
    if (!s.closed) {
        return;
    }
    const qreal optimalDeg = qRadiansToDegrees(principalAngleRad(s));
    qreal halfX = 0.0, halfY = 0.0;
    QPointF center;
    if (!orientedBoxAtAngle(s, optimalDeg, halfX, halfY, center)) {
        return;
    }
    const QVector<QPointF> optimalOutline =
        ShapePresets::sampledEllipse(center, halfX, halfY, optimalDeg, 72);
    const qreal score = scoreFromStats(
                            outlineStats(s.sampled, optimalOutline, true), s.diag)
                        + 0.1 * ellipseRoughness(s, center, halfX, halfY, optimalDeg);

    qreal finalDeg = optimalDeg;
    QVector<QPointF> finalOutline = optimalOutline;
    if (params.snapRotation) {
        finalDeg = snapAngleDeg(optimalDeg, params.rotationSnapDeg);
        if (!qFuzzyCompare(finalDeg, optimalDeg)) {
            qreal snappedX = 0.0, snappedY = 0.0;
            QPointF snappedCenter;
            if (orientedBoxAtAngle(s, finalDeg, snappedX, snappedY, snappedCenter)) {
                finalOutline = ShapePresets::sampledEllipse(
                    snappedCenter, snappedX, snappedY, finalDeg, 72);
            } else {
                finalDeg = optimalDeg;
            }
        }
    }

    Candidate c;
    c.shapeId = ShapeId::Ellipse;
    c.templateId = QStringLiteral("ellipse");
    c.closed = true;
    c.smooth = true;
    c.rotationDeg = finalDeg;
    c.points = finalOutline;
    c.score = score;
    addCandidate(candidates, c);
}

void addPolygonCandidates(const Prepared& s, const ShapeRecognizeParams& params,
                          QVector<Candidate>& candidates)
{
    const QVector<ShapeTemplate>& templates = ShapePresets::templates();
    for (const ShapeTemplate& t : templates) {
        if (t.shapeId == ShapeId::Line || t.shapeId == ShapeId::Rect
            || t.shapeId == ShapeId::Ellipse) {
            continue;   // handled by the specialised fitters
        }
        if (t.closed != s.closed) {
            continue;
        }
        const int expectedCorners = t.corners.size();
        const int cornerDiff = qAbs(s.sharpCorners - expectedCorners);
        // Rounded corners can add one detected corner per vertex, so the count
        // is a tie-breaker, not a gate. The outline residual does the real work.
        qreal cornerPenalty = 0.0;
        if (t.shapeId == ShapeId::Arrow) {
            // Retracing makes the detected corner count noisy: no penalty.
            if (s.sharpCorners < 2 || s.sharpCorners > 9) {
                continue;
            }
        } else {
            cornerPenalty = 0.005 * qMax<int>(0, cornerDiff - 1);
        }

        const QVector<QPointF> templatePoints =
            t.closed ? resampleClosed(t.corners, params.resampleCount)
                     : resampleOpen(t.corners, params.resampleCount);
        if (templatePoints.size() != params.resampleCount) {
            continue;
        }

        const int shifts = t.closed ? params.resampleCount : 1;
        qreal bestScore = std::numeric_limits<qreal>::infinity();
        Similarity bestFit;
        QVector<QPointF> bestP;

        for (int direction : {1, -1}) {
            if (!t.closed && direction < 0) {
                continue;   // arrow keeps its drawing direction
            }
            for (int shift = 0; shift < shifts; ++shift) {
                QVector<QPointF> P(params.resampleCount);
                for (int i = 0; i < params.resampleCount; ++i) {
                    int index = t.closed
                                    ? (shift + direction * i + 2 * params.resampleCount)
                                          % params.resampleCount
                                    : i;
                    P[i] = s.sampled[index];
                }
                // Score with the best-fitting rotation; the 15 degree snap is
                // applied to the winning candidate afterwards, so a shape drawn
                // slightly off-axis is still classified by its true geometry.
                const Similarity fit = fitSimilarity(P, templatePoints, false, 0.0);
                if (!fit.ok) {
                    continue;
                }
                const QVector<QPointF> transformed =
                    applySimilarity(t.corners, fit);
                const qreal residual = scoreFromStats(
                    outlineStats(s.sampled, transformed, t.closed), s.diag);
                // Mild prior against polygons: a smooth closed curve is closer
                // to an ellipse than to any regular polygon, and without this a
                // hand-drawn circle can edge out the ellipse on raw distance.
                const qreal score = (residual + cornerPenalty) * 1.05;
                if (score < bestScore) {
                    bestScore = score;
                    bestFit = fit;
                    bestP = P;
                }
            }
        }

        if (bestP.isEmpty() || !bestFit.ok) {
            continue;
        }
        if (params.snapRotation) {
            const qreal optimalDeg = qRadiansToDegrees(bestFit.angleRad);
            const qreal snappedDeg = snapAngleDeg(optimalDeg, params.rotationSnapDeg);
            if (!qFuzzyCompare(snappedDeg, optimalDeg)) {
                const Similarity snapped = fitSimilarity(
                    bestP, templatePoints, true, qDegreesToRadians(snappedDeg));
                if (snapped.ok) {
                    bestFit = snapped;
                }
            }
        }
        const QVector<QPointF> bestPoints = applySimilarity(t.corners, bestFit);
        if (bestPoints.isEmpty()) {
            continue;
        }
        Candidate c;
        c.shapeId = t.shapeId;
        c.templateId = t.templateId;
        c.closed = t.closed;
        c.smooth = t.smooth;
        c.score = bestScore;
        c.rotationDeg = qRadiansToDegrees(bestFit.angleRad);
        c.points = bestPoints;
        addCandidate(candidates, c);
    }
}

} // namespace

ShapeFitResult ShapeRecognizer::recognize(const QVector<StrokePoint>& stroke,
                                          const ShapeRecognizeParams& params)
{
    QVector<QPointF> points;
    points.reserve(stroke.size());
    for (const StrokePoint& sp : stroke) {
        points.append(sp.pos);
    }
    return recognize(points, params);
}

namespace {

/// Run every fitter and return the candidates, best first.
QVector<Candidate> collectCandidates(const QVector<QPointF>& points,
                                     const ShapeRecognizeParams& params,
                                     bool* preparedOk = nullptr)
{
    QVector<Candidate> candidates;
    Prepared prepared;
    if (!prepareStroke(points, params.resampleCount, prepared)) {
        if (preparedOk) *preparedOk = false;
        return candidates;
    }
    if (preparedOk) *preparedOk = true;
    candidates.reserve(8);
    addLineCandidate(prepared, params, candidates);
    addRectCandidate(prepared, params, candidates);
    addEllipseCandidate(prepared, params, candidates);
    addPolygonCandidates(prepared, params, candidates);
    std::sort(candidates.begin(), candidates.end(),
              [](const Candidate& a, const Candidate& b) {
                  return a.score < b.score;
              });
    return candidates;
}

} // namespace

ShapeFitResult ShapeRecognizer::recognize(const QVector<QPointF>& points,
                                          const ShapeRecognizeParams& params)
{
    ShapeFitResult result;
    if (points.size() < 4 || params.resampleCount < 8) {
        return result;
    }
    QVector<Candidate> candidates = collectCandidates(points, params);
    if (candidates.isEmpty()) {
        return result;
    }
    const Candidate* chosen = &candidates.first();
    if (chosen->score > params.maxScore) {
        return result;
    }
    if (candidates.size() > 1) {
        const Candidate& second = candidates[1];
        const bool marginOk = second.score >= chosen->score * params.minMargin;
        const bool tieOk = (second.score - chosen->score) <= params.tieEpsilon;
        if (!marginOk && !tieOk) {
            return result;      // ambiguous: keep the freehand stroke
        }
        // A smooth closed curve is closer to an ellipse than to any regular
        // polygon. When an ellipse and a polygon are effectively tied, prefer
        // the ellipse; a cleanly drawn hexagon/triangle wins by much more than
        // this window, so it keeps winning.
        constexpr qreal kEllipseTieWindow = 0.002;
        if (second.shapeId == ShapeId::Ellipse
            && chosen->shapeId != ShapeId::Ellipse
            && (second.score - chosen->score) <= kEllipseTieWindow) {
            chosen = &second;
        }
    }
    const Candidate& best = *chosen;

    result.matched = true;
    result.shapeId = best.shapeId;
    result.templateId = best.templateId;
    result.closed = best.closed;
    result.smooth = best.smooth;
    result.score = best.score;
    result.rotationDeg = best.rotationDeg;
    result.points = best.points;
    return result;
}

QVector<ShapeRecognizer::CandidateScore> ShapeRecognizer::scoreCandidates(
    const QVector<QPointF>& points, const ShapeRecognizeParams& params)
{
    QVector<CandidateScore> scores;
    if (points.size() < 4 || params.resampleCount < 8) {
        return scores;
    }
    const QVector<Candidate> candidates = collectCandidates(points, params);
    scores.reserve(candidates.size());
    for (const Candidate& c : candidates) {
        scores.append(CandidateScore{c.shapeId, c.templateId, c.score});
    }
    return scores;
}
