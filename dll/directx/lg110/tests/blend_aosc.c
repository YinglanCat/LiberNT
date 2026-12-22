/*
 * PROJECT:     LiberNT LG110 tests
 * LICENSE:     GPL-3.0-or-later (https://spdx.org/licenses/GPL-3.0-or-later)
 * PURPOSE:     Isolate DWM BlendInvert factors on AOSC with offscreen EGL/GLES2 draws
 * COPYRIGHT:   Copyright 2026 LiberNT
 */
#include <EGL/egl.h>
#include <GLES2/gl2.h>
#include <GLES2/gl2ext.h>
#include <stdio.h>
#include <stdlib.h>
#include <string.h>

#define COUNT(a) (sizeof(a) / sizeof((a)[0]))
#define CHECK_EGL(x) do { if (!(x)) { fprintf(stderr, "line %d: %s (EGL=%#x)\n", \
    __LINE__, #x, (unsigned)eglGetError()); exit(EXIT_FAILURE); } } while (0)
#define CHECK(x) do { if (!(x)) { fprintf(stderr, "line %d: %s (GL=%#x)\n", \
    __LINE__, #x, glGetError()); exit(EXIT_FAILURE); } } while (0)

enum { Side = 64 };
static const GLubyte Destination[4] = {51, 102, 153, 85};
static const GLubyte Source[][4] =
{
    {0, 0, 0, 255}, {255, 255, 255, 255}, {255, 0, 0, 255}, {0, 255, 0, 0},
    {0, 0, 255, 85}, {60, 135, 210, 0}, {60, 135, 210, 85}, {60, 135, 210, 255}
};
_Static_assert(Side % COUNT(Source) == 0, "Each stripe must cover whole pixels");
enum { StripeWidth = Side / COUNT(Source) };

static const struct
{
    char Name;
    GLenum Src, Dst;
} Cases[] =
{
    {'A', GL_SRC_ALPHA, GL_ONE_MINUS_SRC_ALPHA},
    {'B', GL_ONE_MINUS_DST_COLOR, GL_ONE_MINUS_SRC_ALPHA},
    {'C', GL_SRC_ALPHA, GL_ONE_MINUS_SRC_COLOR},
    {'D', GL_ONE_MINUS_DST_COLOR, GL_ONE_MINUS_SRC_COLOR}
};

static void CheckGl(int Line)
{
    GLenum Error = glGetError();
    if (Error != GL_NO_ERROR)
    {
        fprintf(stderr, "line %d: GL error %#x\n", Line, Error);
        exit(EXIT_FAILURE);
    }
}

static int HasBgra(void)
{
    static const char Name[] = "GL_EXT_texture_format_BGRA8888";
    const char *Extensions = (const char *)glGetString(GL_EXTENSIONS);
    const char *Start = Extensions;
    CHECK(Extensions);
    while ((Start = strstr(Start, Name)) != NULL)
    {
        const char *End = Start + sizeof(Name) - 1;
        if ((Start == Extensions || Start[-1] == ' ') && (*End == ' ' || !*End))
            return 1;
        Start = End;
    }
    return 0;
}

static GLuint Compile(GLenum Stage, const char *Text)
{
    GLuint Shader = glCreateShader(Stage);
    GLint Ok = GL_FALSE;
    CHECK(Shader);
    glShaderSource(Shader, 1, &Text, NULL);
    glCompileShader(Shader);
    glGetShaderiv(Shader, GL_COMPILE_STATUS, &Ok);
    if (!Ok)
    {
        char Log[2048] = {0};
        glGetShaderInfoLog(Shader, sizeof(Log), NULL, Log);
        fprintf(stderr, "shader %#x: %s\n", Stage, Log);
        exit(EXIT_FAILURE);
    }
    return Shader;
}

static GLuint CreateProgram(void)
{
    GLuint Vs = Compile(GL_VERTEX_SHADER,
        "attribute vec2 position; varying mediump vec2 uv;\n"
        "void main() { gl_Position=vec4(position,0.,1.); uv=position*0.5+0.5; }\n");
    GLuint Ps = Compile(GL_FRAGMENT_SHADER,
        "precision mediump float; varying mediump vec2 uv; uniform sampler2D image;\n"
        "void main() { gl_FragColor=texture2D(image,uv); }\n");
    GLuint Program = glCreateProgram();
    GLint Ok = GL_FALSE, Image;
    CHECK(Program);
    glAttachShader(Program, Vs);
    glAttachShader(Program, Ps);
    glBindAttribLocation(Program, 0, "position");
    glLinkProgram(Program);
    glGetProgramiv(Program, GL_LINK_STATUS, &Ok);
    if (!Ok)
    {
        char Log[2048] = {0};
        glGetProgramInfoLog(Program, sizeof(Log), NULL, Log);
        fprintf(stderr, "program: %s\n", Log);
        exit(EXIT_FAILURE);
    }
    glDeleteShader(Vs);
    glDeleteShader(Ps);
    glUseProgram(Program);
    Image = glGetUniformLocation(Program, "image");
    CHECK(Image >= 0);
    glUniform1i(Image, 0);
    return Program;
}

static GLuint Texture(GLenum Format, GLsizei Width, GLsizei Height, const void *Data)
{
    GLuint Id = 0;
    glGenTextures(1, &Id);
    glBindTexture(GL_TEXTURE_2D, Id);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MIN_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_MAG_FILTER, GL_NEAREST);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_S, GL_CLAMP_TO_EDGE);
    glTexParameteri(GL_TEXTURE_2D, GL_TEXTURE_WRAP_T, GL_CLAMP_TO_EDGE);
    glTexImage2D(GL_TEXTURE_2D, 0, (GLint)Format, Width, Height, 0, Format, GL_UNSIGNED_BYTE, Data);
    CheckGl(__LINE__);
    return Id;
}

static void Expected(char Name, const GLubyte *Src, GLubyte *Out)
{
    for (unsigned i = 0; i < 3; ++i)
    {
        unsigned S = Src[i], D = Destination[i], A = Src[3];
        unsigned Sf = Name == 'B' || Name == 'D' ? 255 - D : A;
        unsigned Df = Name == 'C' || Name == 'D' ? 255 - S : 255 - A;
        unsigned Sum = (S * Sf + D * Df + 127) / 255;
        Out[i] = (GLubyte)(Sum > 255 ? 255 : Sum);
    }
    Out[3] = Destination[3];
}

static int Draw(unsigned Index)
{
    GLubyte Pixels[Side][Side][4];
    char Name = Cases[Index].Name;
    unsigned Bad = 0;

    glClear(GL_COLOR_BUFFER_BIT);
    glFinish();
    glReadPixels(0, 0, Side, Side, GL_RGBA, GL_UNSIGNED_BYTE, Pixels);
    CheckGl(__LINE__);
    for (unsigned y = 0; y < Side; ++y)
        for (unsigned x = 0; x < Side; ++x)
            if (memcmp(Pixels[y][x], Destination, 4) != 0)
            {
                const GLubyte *P = Pixels[y][x];
                fprintf(stderr, "case=%c clear (%u,%u) expected 33669955, got %02x%02x%02x%02x\n",
                        Name, x, y, P[0], P[1], P[2], P[3]);
                return 0;
            }

    fprintf(stderr, "LG110BLEND case=%c BEGIN src=%#x dst=%#x alpha=ZERO,ONE\n",
            Name, Cases[Index].Src, Cases[Index].Dst);
    glBlendFuncSeparate(Cases[Index].Src, Cases[Index].Dst, GL_ZERO, GL_ONE);
    glDrawArrays(GL_TRIANGLE_STRIP, 0, 4);
    glFinish();
    CheckGl(__LINE__);
    fprintf(stderr, "LG110BLEND case=%c END\n", Name);
    glReadPixels(0, 0, Side, Side, GL_RGBA, GL_UNSIGNED_BYTE, Pixels);
    CheckGl(__LINE__);
    for (unsigned i = 0; i < COUNT(Source); ++i)
    {
        unsigned Left = i * StripeWidth, Right = Left + StripeWidth;
        const GLubyte *S = Source[i], *P = Pixels[Side / 2][(Left + Right) / 2];
        GLubyte E[4];
        unsigned Errors = 0;
        Expected(Name, S, E);
        for (unsigned y = 0; y < Side; ++y)
            for (unsigned x = Left; x < Right; ++x)
                if (memcmp(Pixels[y][x], E, 4) != 0)
                {
                    if (!Bad && !Errors)
                    {
                        const GLubyte *Actual = Pixels[y][x];
                        fprintf(stderr, "case=%c first mismatch (%u,%u) stripe=%u got %02x%02x%02x%02x\n",
                                Name, x, y, i, Actual[0], Actual[1], Actual[2], Actual[3]);
                    }
                    ++Errors;
                }
        printf("%c stripe=%u src=%02x%02x%02x%02x expect=%02x%02x%02x%02x center=%02x%02x%02x%02x bad=%u\n",
               Name, i, S[0], S[1], S[2], S[3], E[0], E[1], E[2], E[3], P[0], P[1], P[2], P[3], Errors);
        Bad += Errors;
    }
    printf("case=%c %s bad=%u/%d\n", Name, Bad ? "FAIL" : "PASS", Bad, Side * Side);
    return Bad == 0;
}

static int Run(char Selected, int Bgra)
{
    static const GLfloat Vertices[] = {-1, -1, 1, -1, -1, 1, 1, 1};
    static const GLenum Channels[] = {GL_RED_BITS, GL_GREEN_BITS, GL_BLUE_BITS, GL_ALPHA_BITS};
    GLuint Fbo = 0, Target, Input, Program;
    GLint Bits[4] = {0}, Samples = -1;
    int Ok = 1;

    glGenFramebuffers(1, &Fbo);
    glBindFramebuffer(GL_FRAMEBUFFER, Fbo);
    Target = Texture(Bgra ? GL_BGRA_EXT : GL_RGBA, Side, Side, NULL);
    glFramebufferTexture2D(GL_FRAMEBUFFER, GL_COLOR_ATTACHMENT0, GL_TEXTURE_2D, Target, 0);
    CHECK(glCheckFramebufferStatus(GL_FRAMEBUFFER) == GL_FRAMEBUFFER_COMPLETE);
    for (unsigned i = 0; i < COUNT(Channels); ++i)
        glGetIntegerv(Channels[i], Bits + i);
    glGetIntegerv(GL_SAMPLES, &Samples);
    printf("FBO=%s %dx%d bits=%d/%d/%d/%d samples=%d read=RGBA dst=33669955\n",
           Bgra ? "BGRA" : "RGBA", Side, Side, Bits[0], Bits[1], Bits[2], Bits[3], Samples);
    CHECK(Bits[0] == 8 && Bits[1] == 8 && Bits[2] == 8 && Bits[3] == 8 && Samples == 0);
    Input = Texture(GL_RGBA, COUNT(Source), 1, Source);
    Program = CreateProgram();
    glVertexAttribPointer(0, 2, GL_FLOAT, GL_FALSE, 0, Vertices);
    glEnableVertexAttribArray(0);
    glViewport(0, 0, Side, Side);
    glDisable(GL_DITHER);
    glColorMask(GL_TRUE, GL_TRUE, GL_TRUE, GL_TRUE);
    glClearColor(Destination[0] / 255.f, Destination[1] / 255.f, Destination[2] / 255.f, Destination[3] / 255.f);
    glEnable(GL_BLEND);
    glBlendEquationSeparate(GL_FUNC_ADD, GL_FUNC_ADD);
    CheckGl(__LINE__);
    for (unsigned i = 0; i < COUNT(Cases); ++i)
        if ((!Selected || Selected == Cases[i].Name) && !Draw(i))
            Ok = 0;
    glUseProgram(0);
    glDeleteProgram(Program);
    glDeleteFramebuffers(1, &Fbo);
    glDeleteTextures(1, &Target);
    glDeleteTextures(1, &Input);
    CheckGl(__LINE__);
    return Ok;
}

int main(int argc, char **argv)
{
    static const EGLint Attributes[] = {EGL_SURFACE_TYPE, EGL_PBUFFER_BIT, EGL_RENDERABLE_TYPE, EGL_OPENGL_ES2_BIT, EGL_NONE};
    static const EGLint Size[] = {EGL_WIDTH, 1, EGL_HEIGHT, 1, EGL_NONE};
    static const EGLint Version[] = {EGL_CONTEXT_CLIENT_VERSION, 2, EGL_NONE};
    EGLDisplay Display;
    EGLSurface Surface;
    EGLContext Context;
    EGLConfig Config;
    EGLint Count;
    const char *Vendor, *GlVersion, *Renderer;
    char Selected = 0;
    int AllowOther = 0, Bgra = 0, Ok = 0;

    setvbuf(stdout, NULL, _IOLBF, 0);
    for (int i = 1; i < argc; ++i)
    {
        if (!strcmp(argv[i], "--allow-other"))
            AllowOther = 1;
        else if (!strcmp(argv[i], "--bgra"))
            Bgra = 1;
        else if (!strcmp(argv[i], "--case") && !Selected && i + 1 < argc &&
                 strlen(argv[i + 1]) == 1 && strchr("ABCD", argv[i + 1][0]))
            Selected = argv[++i][0];
        else
        {
            fprintf(stderr, "Usage: %s [--case A|B|C|D] [--bgra] [--allow-other]\n", argv[0]);
            return 2;
        }
    }
    Display = eglGetDisplay(EGL_DEFAULT_DISPLAY);
    CHECK_EGL(Display != EGL_NO_DISPLAY);
    CHECK_EGL(eglInitialize(Display, NULL, NULL));
    CHECK_EGL(eglBindAPI(EGL_OPENGL_ES_API));
    CHECK_EGL(eglChooseConfig(Display, Attributes, &Config, 1, &Count) && Count == 1);
    Surface = eglCreatePbufferSurface(Display, Config, Size);
    CHECK_EGL(Surface != EGL_NO_SURFACE);
    Context = eglCreateContext(Display, Config, EGL_NO_CONTEXT, Version);
    CHECK_EGL(Context != EGL_NO_CONTEXT);
    CHECK_EGL(eglMakeCurrent(Display, Surface, Surface, Context));
    Vendor = eglQueryString(Display, EGL_VENDOR);
    CHECK_EGL(Vendor);
    GlVersion = (const char *)glGetString(GL_VERSION);
    Renderer = (const char *)glGetString(GL_RENDERER);
    CHECK(GlVersion && Renderer);
    printf("EGL=%s GL=%s renderer=%s\n", Vendor, GlVersion, Renderer);
    if (!AllowOther && !strstr(Renderer, "LoongGPU(TM) LG110"))
        fprintf(stderr, "Expected AOSC LoongGPU(TM) LG110; use --allow-other only for reference tests.\n");
    else if (Bgra && !HasBgra())
        fprintf(stderr, "--bgra requires GL_EXT_texture_format_BGRA8888; omit --bgra to test RGBA.\n");
    else
        Ok = Run(Selected, Bgra);
    CHECK_EGL(eglMakeCurrent(Display, EGL_NO_SURFACE, EGL_NO_SURFACE, EGL_NO_CONTEXT));
    CHECK_EGL(eglDestroyContext(Display, Context));
    CHECK_EGL(eglDestroySurface(Display, Surface));
    CHECK_EGL(eglTerminate(Display));
    return Ok ? EXIT_SUCCESS : EXIT_FAILURE;
}
