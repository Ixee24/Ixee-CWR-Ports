#pragma once

#ifdef __ANDROID__

enum VirtualButtonType
{
    VB_WASD = 1,
    VB_LOOK = 2,
    VB_FIRE_LOOK = 3,
    VB_ADS_LOOK = 4,
    VB_ACTION = 5,
    VB_KEY = 6,
    VB_ZOOM_LOOK = 7,
    VB_TAPHOLD = 8,
    VB_TOGGLE = 9
};

struct VirtualButtonDef
{
    const char* name = nullptr;
    float x = 0.0f;
    float y = 0.0f;
    float r = 0.0f;
    int type = 0;
    int data = 0;
    int data2 = 0;
};

struct VirtualTouchRenderState
{
    bool active = false;
    bool toggled = false;
    float currX = 0.0f;
    float currY = 0.0f;
};

extern VirtualButtonDef g_mobileButtons[];
extern const int g_numMobileButtons;
extern VirtualTouchRenderState g_mobileRenderState[32];
extern bool g_mobileTouchControlsVisible;

#endif // __ANDROID__
