#include <algorithm>
#include <fstream>
#include <assert.h>
#include <Combiner.h>
#include <Graphics/OpenGLContext/opengl_CachedFunctions.h>
#include <Graphics/OpenGLContext/opengl_Utils.h>
#include "glsl_Utils.h"
#include "glsl_UniformBufferManager.h"
#include "glsl_CombinerProgramImpl.h"

using namespace glsl;

CombinerProgramImpl::CombinerProgramImpl(const CombinerKey & _key,
	GLuint _program,
	opengl::CachedUseProgram * _useProgram,
	const CombinerInputs & _inputs,
	UniformGroups && _uniforms,
	CombinerUBOManager * _uboManager)
: m_bNeedUpdate(true)
, m_key(_key)
, m_program(_program)
, m_useProgram(_useProgram)
, m_inputs(_inputs)
, m_uboManager(_uboManager)
{
	m_uniforms.reserve(_uniforms.size());
	for (auto & u : _uniforms) {
		if (u->isImmutable())
			m_immutableUniforms.push_back(std::move(u));
		else
			m_uniforms.push_back(std::move(u));
	}
}


CombinerProgramImpl::~CombinerProgramImpl()
{
	m_useProgram->useProgram(graphics::ObjectHandle::null);
	glDeleteProgram(GLuint(m_program));
}

void CombinerProgramImpl::activate()
{
	m_useProgram->useProgram(m_program);
}

void CombinerProgramImpl::update(bool _force)
{
	_force |= m_bNeedUpdate;
	m_bNeedUpdate = false;
	m_useProgram->useProgram(m_program);
	if (m_uboManager != nullptr)
		m_uboManager->update(m_key, m_inputs);
	if (_force) {
		for (auto & u : m_immutableUniforms)
			u->update(true);
	}
	for (auto & u : m_uniforms)
		u->update(_force);
}

const CombinerKey & CombinerProgramImpl::getKey() const
{
	return m_key;
}

bool CombinerProgramImpl::usesTexture() const
{
	return m_inputs.usesTexture();
}

bool CombinerProgramImpl::usesTile(u32 _t) const
{
	return m_inputs.usesTile(_t);
}

bool CombinerProgramImpl::usesShade() const
{
	return m_inputs.usesShade();
}

bool CombinerProgramImpl::usesLOD() const
{
	return m_inputs.usesLOD();
}

bool CombinerProgramImpl::usesHwLighting() const
{
	return m_inputs.usesHwLighting();
}

bool CombinerProgramImpl::getBinaryForm(std::vector<char> & _buffer)
{
	GLint  binaryLength;
	glGetProgramiv(GLuint(m_program), GL_PROGRAM_BINARY_LENGTH, &binaryLength);

	if (binaryLength < 1)
		return false;

	std::vector<char> binary(binaryLength);

	GLenum binaryFormat;
	glGetProgramBinary(GLuint(m_program), binaryLength, &binaryLength, &binaryFormat, binary.data());
	if (opengl::Utils::isGLError())
		return false;

	u64 key = m_key.getMux();
	int inputs(m_inputs);

	int totalSize = sizeof(key)+sizeof(inputs)+sizeof(binaryFormat)+
		sizeof(binaryLength)+binaryLength;
	_buffer.resize(totalSize);

	char* keyData = reinterpret_cast<char*>(&key);
	std::copy_n(keyData, sizeof(key), _buffer.data());
	int offset = sizeof(key);

	char* inputData = reinterpret_cast<char*>(&inputs);
	std::copy_n(inputData, sizeof(inputs), _buffer.data() + offset);
	offset += sizeof(inputs);

	char* binaryFormatData = reinterpret_cast<char*>(&binaryFormat);
	std::copy_n(binaryFormatData, sizeof(binaryFormat), _buffer.data() + offset);
	offset += sizeof(binaryFormat);

	char* binaryLengthData = reinterpret_cast<char*>(&binaryLength);
	std::copy_n(binaryLengthData, sizeof(binaryLength), _buffer.data() + offset);
	offset += sizeof(binaryLength);

	std::copy_n(binary.data(), binaryLength, _buffer.data() + offset);

	return true;
}
