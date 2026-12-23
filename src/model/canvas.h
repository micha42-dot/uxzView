// SPDX-License-Identifier: GPL-3.0-or-later
#pragma once
#include "model.h"
#include <QMatrix4x4>
#include <QMouseEvent>
#include <QOpenGLContext>
#include <QOpenGLFramebufferObject>
#include <QOpenGLFunctions_3_3_Core>
#include <QOpenGLShaderProgram>
#include <QOpenGLWidget>
#include <QWheelEvent>
#include <algorithm>
#include <cmath>
#include <memory>

namespace ix3d {
class Canvas final : public QOpenGLWidget, protected QOpenGLFunctions_3_3_Core {
    Model model;
    std::unique_ptr<QOpenGLShaderProgram> program;
    GLuint vao = 0, buffer = 0, indexBuffer = 0;
    std::vector<GLuint> textures;
    bool dirty = false, autoFit = true;
    float horizontal = 1, vertical = 1;
    void measure() {
        QMatrix4x4 rotation;
        rotation.rotate(pitch, 1, 0, 0);
        rotation.rotate(yaw, 0, 1, 0);
        horizontal = vertical = .01f;
        for (const auto &v : model.vertices) {
            auto p = rotation.mapVector((v.p - model.center) / model.radius);
            horizontal = std::max(horizontal, std::abs(p.x()));
            vertical = std::max(vertical, std::abs(p.y()));
        }
    }
    float pitch = 0, yaw = 0, zoom = 1;
    QPointF last, shift;
    static constexpr auto vertex = R"(
#version 330 core
layout(location=0) in vec3 position;
layout(location=1) in vec3 normal;
layout(location=2) in vec2 uv;
layout(location=3) in vec4 color;
uniform mat4 mvp;
uniform mat3 rotation;
out vec3 N;
out vec2 tex;
out vec4 tint;
void main(){
    gl_Position=mvp*vec4(position,1);
    N=rotation*normal;
    tex=uv;
    tint=color;
})";
    static constexpr auto fragment = R"(
#version 330 core
in vec3 N;
in vec2 tex;
in vec4 tint;
out vec4 pixel;
uniform sampler2D albedo;
uniform vec4 factor;
uniform bool textured, unlit, wire, edges, blendAlpha;
uniform float metal, rough, cutoff;
uniform int light;
void main(){
    vec4 c=factor*tint;
    if(textured) c*=texture(albedo,tex);
    if(c.a<cutoff) discard;
    vec3 n=normalize(N);
    if(n.z<0.) n=-n;
    vec3 l=normalize(light==1?vec3(.6,.9,.4):vec3(-.6,.7,.8));
    float diff=max(dot(n,l),0.);
    float shine=pow(max(dot(n,normalize(l+vec3(0,0,1))),0.),mix(100.,6.,rough));
    float rim=pow(1.-clamp(n.z,0.,1.),3.);
    vec3 key=light==1?vec3(1.,.86,.68):vec3(1.);
    vec3 base=c.rgb*(vec3(.16,.19,.25)+key*diff*.66+max(n.y,0.)*.105);
    base+=mix(vec3(1.),c.rgb,metal)*shine*(.09+.55*(1.-rough));
    base+=rim*vec3(.065,.11,.17);
    if(light==2) base=c.rgb*(.43+.57*max(0.,n.z));
    if(unlit) base=c.rgb;
    if(wire) base=edges?vec3(.13,.73,1.):base*.18;
    pixel=vec4(pow(max(base,vec3(0.)),vec3(1./2.2)),blendAlpha?c.a:1.);
})";
    void release() {
        if (!vao)
            return;
        makeCurrent();
        glDeleteTextures(GLsizei(textures.size()), textures.data());
        textures.clear();
        glDeleteBuffers(1, &buffer);
        glDeleteBuffers(1, &indexBuffer);
        glDeleteVertexArrays(1, &vao);
        vao = buffer = 0;
        program.reset();
        dirty = true;
        doneCurrent();
    }
    void initializeGL() override {
        if (!initializeOpenGLFunctions()) {
            failure = "OpenGL 3.3 required";
            return;
        }
        connect(context(), &QOpenGLContext::aboutToBeDestroyed, this, [this] { release(); });
        glGenVertexArrays(1, &vao);
        glGenBuffers(1, &buffer);
        glGenBuffers(1, &indexBuffer);
        program = std::make_unique<QOpenGLShaderProgram>();
        if (!program->addShaderFromSourceCode(QOpenGLShader::Vertex, vertex) ||
            !program->addShaderFromSourceCode(QOpenGLShader::Fragment, fragment) || !program->link()) {
            failure = program->log();
            return;
        }
        failure.clear();
    }
    void upload() {
        glBindBuffer(GL_ELEMENT_ARRAY_BUFFER, indexBuffer);
        glBufferData(GL_ELEMENT_ARRAY_BUFFER, GLsizeiptr(model.indices.size() * sizeof(quint32)),
                     model.indices.data(), GL_STATIC_DRAW);
        glBindBuffer(GL_ARRAY_BUFFER, buffer);
        glBufferData(GL_ARRAY_BUFFER, GLsizeiptr(model.vertices.size() * sizeof(Vertex)),
                     model.vertices.data(), GL_STATIC_DRAW);
        auto attribute = [&](GLuint slot, int size, size_t at) {
            glEnableVertexAttribArray(slot);
            glVertexAttribPointer(slot, size, GL_FLOAT, GL_FALSE, sizeof(Vertex),
                                  reinterpret_cast<void *>(at));
        };
        attribute(0, 3, offsetof(Vertex, p));
        attribute(1, 3, offsetof(Vertex, normal));
        attribute(2, 2, offsetof(Vertex, uv));
        attribute(3, 4, offsetof(Vertex, color));
        glDeleteTextures(GLsizei(textures.size()), textures.data());
        textures.resize(model.textures.size());
        glGenTextures(GLsizei(textures.size()), textures.data());
        for (size_t i = 0; i < textures.size(); i++) {
            const auto &image = model.textures[i];
            glBindTexture(GL_TEXTURE_2D, textures[i]);
            glTexImage2D(GL_TEXTURE_2D, 0, GL_SRGB8_ALPHA8, image.width(), image.height(), 0, GL_RGBA,
                         GL_UNSIGNED_BYTE, image.constBits());
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_LINEAR_MIPMAP_LINEAR);
            glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_LINEAR);
            glGenerateMipmap(GL_TEXTURE_2D);
        }
        dirty = false;
        if (glGetError() != GL_NO_ERROR)
            failure = "GPU upload failed";
    }
    void draw(QSize size, bool alpha) {
        if (!failure.isEmpty() || !program || size.isEmpty())
            return;
        glViewport(0, 0, size.width(), size.height());
        glEnable(GL_DEPTH_TEST);
        glDepthMask(GL_TRUE);
        if (alpha)
            glClearColor(0, 0, 0, 0);
        else if (background == 1)
            glClearColor(.94f, .95f, .97f, 1);
        else
            glClearColor(.075f, .094f, .13f, 1);
        glClear(GL_COLOR_BUFFER_BIT | GL_DEPTH_BUFFER_BIT);
        glBindVertexArray(vao);
        glActiveTexture(GL_TEXTURE0);
        if (dirty)
            upload();
        if (model.vertices.empty() || !failure.isEmpty()) {
            glBindVertexArray(0);
            return;
        }
        QMatrix4x4 rotation;
        rotation.rotate(pitch, 1, 0, 0);
        rotation.rotate(yaw, 0, 1, 0);
        QMatrix4x4 mvp;
        float aspect = float(size.width()) / size.height();
        if (autoFit)
            zoom = 1 / std::max(vertical * std::min(aspect, 1.f), horizontal / std::max(aspect, 1.f));
        float half = 1.14f / std::min(aspect, 1.f) / zoom;
        mvp.translate(2 * shift.x(), -2 * shift.y(), 0);
        mvp.ortho(-half * aspect, half * aspect, -half, half, -2, 2);
        mvp *= rotation;
        mvp.scale(1 / model.radius);
        mvp.translate(-model.center);
        program->bind();
        program->setUniformValue("mvp", mvp);
        program->setUniformValue("rotation", rotation.normalMatrix());
        program->setUniformValue("wire", int(wire));
        program->setUniformValue("light", light);
        program->setUniformValue("albedo", 0);
        // Shared indices have no fixed corner number. Use the actual triangle
        // edges over a depth-offset fill instead of deriving edges from vertex IDs.
        for (int pass = 0; pass <= int(wire); ++pass) {
            program->setUniformValue("edges", pass);
            if (wire && pass == 0) {
                glEnable(GL_POLYGON_OFFSET_FILL);
                glPolygonOffset(1.f, 1.f);
            } else if (pass == 1) {
                glDisable(GL_POLYGON_OFFSET_FILL);
                glPolygonMode(GL_FRONT_AND_BACK, GL_LINE);
            }
            glDepthMask(GL_TRUE);
            glDisable(GL_BLEND);
            for (bool blend : {false, true}) {
                if (blend) {
                    glEnable(GL_BLEND);
                    glBlendFuncSeparate(GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA, GL_ONE, GL_ONE_MINUS_SRC_ALPHA);
                    glDepthMask(GL_FALSE);
                }
                for (const auto &b : model.batches) {
                    const auto &m = model.materials[b.material];
                    if (m.blend != blend)
                        continue;
                    program->setUniformValue("factor", m.color);
                    program->setUniformValue("metal", m.metal);
                    program->setUniformValue("rough", m.roughness);
                    program->setUniformValue("cutoff", m.cutoff);
                    program->setUniformValue("unlit", int(m.unlit));
                    program->setUniformValue("blendAlpha", int(m.blend));
                    program->setUniformValue("textured", int(m.texture >= 0));
                    if (m.texture >= 0)
                        glBindTexture(GL_TEXTURE_2D, textures[m.texture]);
                    glDrawElements(GL_TRIANGLES, b.count, GL_UNSIGNED_INT,
                                   reinterpret_cast<void *>(size_t(b.first) * sizeof(quint32)));
                }
            }
        }
        if (wire)
            glPolygonMode(GL_FRONT_AND_BACK, GL_FILL);
        glDepthMask(GL_TRUE);
        glDisable(GL_BLEND);
        glBindVertexArray(0);
        program->release();
    }
    void paintGL() override {
        draw(size() * devicePixelRatioF(), background == 2);
    }
    void mousePressEvent(QMouseEvent *e) override {
        last = e->position();
    }
    void mouseDoubleClickEvent(QMouseEvent *) override {
        reset();
    }
    void mouseMoveEvent(QMouseEvent *e) override {
        auto delta = e->position() - last;
        last = e->position();
        if (e->buttons() & Qt::LeftButton) {
            autoFit = false;
            yaw += delta.x() * .48;
            pitch += delta.y() * .48;
        } else if (e->buttons() & (Qt::RightButton | Qt::MiddleButton))
            shift += QPointF(delta.x() / width(), delta.y() / height());
        update();
    }
    void wheelEvent(QWheelEvent *e) override {
        autoFit = false;
        zoom = std::clamp(zoom * float(std::pow(1.15, e->angleDelta().y() / 120.)), .03f, 90.f);
        update();
    }

  public:
    bool wire = false;
    int light = 0, background = 0;
    QString failure;
    ~Canvas() override {
        if (context())
            disconnect(context(), nullptr, this, nullptr);
        release();
    }
    void reset() {
        yaw = -25;
        pitch = 16;
        zoom = 1;
        shift = {};
        autoFit = true;
        measure();
        update();
    }
    void setModel(Model data) {
        model = std::move(data);
        if (program && program->isLinked())
            failure.clear();
        dirty = true;
        reset();
    }
    QImage snapshot(QSize pixels, bool alpha) {
        if (!isValid() || !failure.isEmpty())
            return {};
        makeCurrent();
        QImage result;
        {
            QOpenGLFramebufferObjectFormat format;
            format.setAttachment(QOpenGLFramebufferObject::CombinedDepthStencil);
            format.setSamples(4);
            format.setInternalTextureFormat(GL_RGBA8);
            QOpenGLFramebufferObject fbo(pixels, format);
            if (fbo.isValid() && fbo.bind()) {
                draw(pixels, alpha);
                if (failure.isEmpty())
                    result = fbo.toImage();
                fbo.release();
            }
        }
        doneCurrent();
        update();
        return result;
    }
};
} // namespace ix3d
