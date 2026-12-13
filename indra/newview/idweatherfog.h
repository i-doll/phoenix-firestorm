/**
 * @file idweatherfog.h
 * @brief <ID> Weather fog: the hooks through which it drives the FS height and volume fog.
 *
 * Part of Five's custom Firestorm fork.
 */

#ifndef ID_WEATHER_FOG_H
#define ID_WEATHER_FOG_H

#include "stdtypes.h"

class LLGLSLShader;

bool idWeatherFogWanted();
bool idWeatherFogWantsVolume();
bool idWeatherFogUploadHeightFog(LLGLSLShader* shader);
bool idWeatherFogAirUniforms(LLGLSLShader* shader, bool use_fog);
void idWeatherFogUploadHaze(LLGLSLShader* shader);
F32  idWeatherFogLightStrength(F32 user, F32 user_strength);
bool idWeatherFogShaderFailed();

#endif // ID_WEATHER_FOG_H
