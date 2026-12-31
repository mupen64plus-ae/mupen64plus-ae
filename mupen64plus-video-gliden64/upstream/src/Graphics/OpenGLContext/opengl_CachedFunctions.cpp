#include <Graphics/Parameters.h>

#include "GLFunctions.h"
#include "opengl_GLInfo.h"
#include "opengl_CachedFunctions.h"

using namespace graphics;
using namespace opengl;

/*---------------CachedEnable-------------*/

CachedEnable::CachedEnable(Parameter _parameter)
: m_parameter(_parameter)
{
}

void CachedEnable::enable(bool _enable)
{
	if (!m_parameter.isValid())
		return;

	if (!update(u32(_enable)))
		return;

	if (_enable) {
		if (m_parameter == enable::BLEND && IS_GL_FUNCTION_VALID(Enablei))
			glEnablei(GLenum(m_parameter), 0);
		else
			glEnable(GLenum(m_parameter));
	} else {
		if (m_parameter == enable::BLEND && IS_GL_FUNCTION_VALID(Disablei))
			glDisablei(GLenum(m_parameter), 0);
		else
			glDisable(GLenum(m_parameter));
	}
}

u32 CachedEnable::get()
{
	return u32(m_cached);
}

/*---------------CachedBindFramebuffer-------------*/

void CachedBindFramebuffer::bind(graphics::Parameter _target, graphics::ObjectHandle _name) {
	const GLenum target = GLenum(_target);
#ifdef CACHED_USE_CACHE2
	if (target == GL_FRAMEBUFFER) {
		if (m_drawValid && m_readValid && m_drawFbo == _name && m_readFbo == _name)
			return;
		m_drawFbo = _name;
		m_readFbo = _name;
		m_drawValid = true;
		m_readValid = true;
	} else if (target == GL_DRAW_FRAMEBUFFER) {
		if (m_drawValid && m_drawFbo == _name)
			return;
		m_drawFbo = _name;
		m_drawValid = true;
	} else if (target == GL_READ_FRAMEBUFFER) {
		if (m_readValid && m_readFbo == _name)
			return;
		m_readFbo = _name;
		m_readValid = true;
	}
#endif
	glBindFramebuffer(target, GLuint(_name));
}

void CachedBindFramebuffer::reset() {
	m_drawFbo.reset();
	m_readFbo.reset();
	m_drawValid = false;
	m_readValid = false;
}

/*---------------CachedBindRenderbuffer-------------*/

void CachedBindRenderbuffer::bind(graphics::Parameter _target, graphics::ObjectHandle _name) {
	if (update(_target, _name))
		glBindRenderbuffer(GLenum(_target), GLuint(_name));
}

/*---------------CachedBindBuffer-------------*/

void CachedBindBuffer::bind(graphics::Parameter _target, graphics::ObjectHandle _name) {
	const GLenum target = GLenum(_target);
#ifdef CACHED_USE_CACHE2
	size_t slot = kNumSlots;
	switch (target) {
	case GL_ARRAY_BUFFER:         slot = 0; break;
	case GL_UNIFORM_BUFFER:       slot = 1; break;
	case GL_PIXEL_PACK_BUFFER:    slot = 2; break;
	case GL_PIXEL_UNPACK_BUFFER:  slot = 3; break;
	default: break; // GL_ELEMENT_ARRAY_BUFFER is VAO-scoped; always pass through.
	}
	if (slot < kNumSlots) {
		if (m_valid[slot] && m_handles[slot] == _name)
			return;
		m_handles[slot] = _name;
		m_valid[slot] = true;
	}
#endif
	glBindBuffer(target, GLuint(_name));
}

void CachedBindBuffer::reset() {
	for (size_t i = 0; i < kNumSlots; ++i) {
		m_handles[i].reset();
		m_valid[i] = false;
	}
}

/*---------------CachedBindTexture-------------*/

void CachedBindTexture::bind(Parameter _tmuIndex, Parameter _target, ObjectHandle _name)
{
	const u32 tmu = u32(_tmuIndex);
	const GLenum target = GLenum(_target);
	// Non-DSA callers (glTexParameteri, glTexSubImage2D, glTexImage2D) rely on
	// GL_TEXTURE0 + tmu being active after bind(), even when the texture is
	// already bound on that TMU.
	if (m_activeTmu != tmu) {
		glActiveTexture(GL_TEXTURE0 + tmu);
		m_activeTmu = tmu;
	}
#ifdef CACHED_USE_CACHE2
	if (tmu < kMaxTmus) {
		Slot & slot = m_slots[tmu];
		if (slot.valid && slot.target == target && slot.name == _name)
			return;
		glBindTexture(target, GLuint(_name));
		slot.target = target;
		slot.name = _name;
		slot.valid = true;
		return;
	}
#endif
	glBindTexture(target, GLuint(_name));
}

void CachedBindTexture::invalidate(ObjectHandle _name)
{
	for (Slot & slot : m_slots) {
		if (slot.valid && slot.name == _name) {
			slot.name.reset();
			slot.valid = false;
		}
	}
}

void CachedBindTexture::reset()
{
	for (Slot & slot : m_slots) {
		slot.target = 0;
		slot.name.reset();
		slot.valid = false;
	}
	m_activeTmu = ~0u;
}

/*---------------CachedCullFace-------------*/

void CachedCullFace::setCullFace(Parameter _mode)
{
	if (update(_mode))
		glCullFace(GLenum(_mode));
}

/*---------------CachedDepthMask-------------*/

void CachedDepthMask::setDepthMask(bool _enable)
{
	if (update(Parameter(u32(_enable))))
		glDepthMask(GLboolean(_enable));
}

/*---------------CachedDepthMask-------------*/

void CachedDepthCompare::setDepthCompare(Parameter _mode)
{
	if (update(_mode))
		glDepthFunc(GLenum(_mode));
}

/*---------------CachedViewport-------------*/

void CachedViewport::setViewport(s32 _x, s32 _y, s32 _width, s32 _height)
{
	if (update(Parameter(_x), Parameter(_y), Parameter(_width), Parameter(_height)))
		glViewport(_x, _y, _width, _height);
}

/*---------------CachedScissor-------------*/

void CachedScissor::setScissor(s32 _x, s32 _y, s32 _width, s32 _height)
{
	if (update(Parameter(_x), Parameter(_y), Parameter(_width), Parameter(_height)))
		glScissor(_x, _y, _width, _height);
}

/*---------------CachedBlending-------------*/

void CachedBlending::setBlending(Parameter _sfactor, Parameter _dfactor)
{
	if (update(_sfactor, _dfactor))
		glBlendFunc(GLenum(_sfactor), GLenum(_dfactor));
}

/*---------------CachedBlendingSeparate-------------*/

void CachedBlendingSeparate::setBlendingSeparate(Parameter _sfactorcolor, Parameter _dfactorcolor, Parameter _sfactoralpha, Parameter _dfactoralpha)
{
	if (update(_sfactorcolor, _dfactorcolor, _sfactoralpha, _dfactoralpha))
		glBlendFuncSeparate(GLenum(_sfactorcolor), GLenum(_dfactorcolor), GLenum(_sfactoralpha), GLenum(_dfactoralpha));
}


/*---------------CachedBlendColor-------------*/

void CachedBlendColor::setBlendColor(f32 _red, f32 _green, f32 _blue, f32 _alpha)
{
	if (update(Parameter(_red), Parameter(_green), Parameter(_blue), Parameter(_alpha)))
		glBlendColor(_red, _green, _blue, _alpha);
}

/*---------------CachedClearColor-------------*/

void CachedClearColor::setClearColor(f32 _red, f32 _green, f32 _blue, f32 _alpha)
{
	if (update(Parameter(_red), Parameter(_green), Parameter(_blue), Parameter(_alpha)))
		glClearColor(_red, _green, _blue, _alpha);
}

/*---------------CachedVertexAttribArray-------------*/

void CachedVertexAttribArray::enableVertexAttribArray(u32 _index, bool _enable)
{
	if (m_attribs[_index] == Parameter(u32(_enable)))
		return;
	m_attribs[_index] = Parameter(u32(_enable));

	if (_enable)
		glEnableVertexAttribArray(_index);
	else
		glDisableVertexAttribArray(_index);
}

void CachedVertexAttribArray::reset()
{
	m_attribs.fill(Parameter());
}

/*---------------CachedUseProgram-------------*/

void CachedUseProgram::useProgram(graphics::ObjectHandle _program)
{
	if (update(_program))
		glUseProgram(GLuint(_program));
}

/*---------------CachedTextureUnpackAlignment-------------*/

void CachedTextureUnpackAlignment::setTextureUnpackAlignment(s32 _param)
{
	if (update(_param))
		glPixelStorei(GL_UNPACK_ALIGNMENT, _param);
}

/*---------------CachedFunctions-------------*/

CachedFunctions::CachedFunctions(const GLInfo & _glinfo)
: m_enables{{
	CachedEnable(enable::BLEND),
	CachedEnable(enable::CULL_FACE),
	CachedEnable(enable::DEPTH_TEST),
	CachedEnable(_glinfo.isGLESX ? Parameter() : enable::DEPTH_CLAMP),
	CachedEnable(enable::CLIP_DISTANCE0),
	CachedEnable(enable::DITHER),
	CachedEnable(enable::POLYGON_OFFSET_FILL),
	CachedEnable(enable::SCISSOR_TEST)
}}
{
}

CachedFunctions::~CachedFunctions()
{
}

void CachedFunctions::reset()
{
	for (auto & enable : m_enables)
		enable.reset();
	for (auto & it : m_enablesFallback)
		it.second.reset();

	m_texparams.clear();
	m_bindTexture.reset();
	m_bindFramebuffer.reset();
	m_bindRenderbuffer.reset();
	m_bindBuffer.reset();
	m_cullFace.reset();
	m_depthMask.reset();
	m_depthCompare.reset();
	m_viewport.reset();
	m_scissor.reset();
	m_blending.reset();
	m_blendingseparate.reset();
	m_blendColor.reset();
	m_clearColor.reset();
	m_attribArray.reset();
	m_useProgram.reset();
}

CachedEnable * CachedFunctions::getCachedEnable(Parameter _parameter)
{
	const u32 key(_parameter);
	switch (key) {
	case GL_BLEND:               return &m_enables[0];
	case GL_CULL_FACE:           return &m_enables[1];
	case GL_DEPTH_TEST:          return &m_enables[2];
	case GL_DEPTH_CLAMP:         return &m_enables[3];
	case GL_CLIP_DISTANCE0:      return &m_enables[4];
	case GL_DITHER:              return &m_enables[5];
	case GL_POLYGON_OFFSET_FILL: return &m_enables[6];
	case GL_SCISSOR_TEST:        return &m_enables[7];
	default:
		break;
	}

	auto it = m_enablesFallback.find(key);
	if (it == m_enablesFallback.end()) {
		auto res = m_enablesFallback.emplace(key, _parameter);
		if (res.second)
			return &(res.first->second);
		return nullptr;
	}
	return &(it->second);
}

CachedBindTexture * CachedFunctions::getCachedBindTexture()
{
	return &m_bindTexture;
}

CachedBindFramebuffer * CachedFunctions::getCachedBindFramebuffer()
{
	return &m_bindFramebuffer;
}

CachedBindRenderbuffer * CachedFunctions::getCachedBindRenderbuffer()
{
	return &m_bindRenderbuffer;
}

CachedBindBuffer * CachedFunctions::getCachedBindBuffer()
{
	return &m_bindBuffer;
}

CachedCullFace * CachedFunctions::getCachedCullFace()
{
	return &m_cullFace;
}

CachedDepthMask * CachedFunctions::getCachedDepthMask()
{
	return &m_depthMask;
}

CachedDepthCompare * CachedFunctions::getCachedDepthCompare()
{
	return &m_depthCompare;
}

CachedViewport * CachedFunctions::getCachedViewport()
{
	return &m_viewport;
}

CachedScissor * CachedFunctions::getCachedScissor()
{
	return &m_scissor;
}

CachedBlending * CachedFunctions::getCachedBlending()
{
	return &m_blending;
}

CachedBlendingSeparate * CachedFunctions::getCachedBlendingSeparate()
{
	return &m_blendingseparate;
}


CachedBlendColor * CachedFunctions::getCachedBlendColor()
{
	return &m_blendColor;
}

CachedClearColor * CachedFunctions::getCachedClearColor()
{
	return &m_clearColor;
}

CachedVertexAttribArray * CachedFunctions::getCachedVertexAttribArray()
{
	return &m_attribArray;
}

CachedUseProgram * CachedFunctions::getCachedUseProgram()
{
	return &m_useProgram;
}

CachedTextureUnpackAlignment * CachedFunctions::getCachedTextureUnpackAlignment()
{
	return &m_unpackAlignment;
}

TextureParams * CachedFunctions::getTexParams()
{
	return &m_texparams;
}
