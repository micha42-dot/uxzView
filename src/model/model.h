// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include <QImage>
#include <QVector2D>
#include <QVector3D>
#include <QVector4D>
#include <vector>

namespace ix3d {
struct Vertex {
    QVector3D p, normal;
    QVector2D uv;
    QVector4D color;
};
struct Material {
    QVector4D color{1, 1, 1, 1};
    float roughness = 1, metal = 0, cutoff = -1;
    int texture = -1;
    bool unlit = false, blend = false;
};
struct Batch {
    int first, count, material;
};
struct Model {
    std::vector<Vertex> vertices;
    std::vector<quint32> indices;
    int reducedTextures = 0, missingTextures = 0;
    std::vector<Material> materials;
    std::vector<QImage> textures;
    std::vector<Batch> batches;
    QVector3D center;
    float radius = 0;
    QString error;
};
Model loadModel(const QString &path, bool thumbnail = false);
} // namespace ix3d
