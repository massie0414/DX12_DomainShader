#pragma once

// =============================================================================
// 自由に飛び回れるカメラ（左手座標系、+Y が上）
//   yaw = 0, pitch = 0 のとき +Z 方向を向く
// =============================================================================

#include <DirectXMath.h>

#include <algorithm>
#include <cmath>

class FlyCamera
{
public:
    void Set(const DirectX::XMFLOAT3& position, float yaw, float pitch)
    {
        m_position = position;
        m_yaw = yaw;
        m_pitch = ClampPitch(pitch);
    }

    // 視点を回す（ラジアン）。deltaYaw: 右が正、deltaPitch: 上が正
    void Rotate(float deltaYaw, float deltaPitch)
    {
        m_yaw += deltaYaw;
        m_pitch = ClampPitch(m_pitch + deltaPitch);
    }

    // 視線の方向に forward、右に right、真上に up だけ動かす
    void Move(float forward, float right, float up)
    {
        using namespace DirectX;
        XMVECTOR position = XMLoadFloat3(&m_position);
        position = XMVectorAdd(position, XMVectorScale(Forward(), forward));
        position = XMVectorAdd(position, XMVectorScale(Right(), right));
        position = XMVectorAdd(position, XMVectorSet(0.0f, up, 0.0f, 0.0f));
        XMStoreFloat3(&m_position, position);
    }

    DirectX::XMVECTOR Forward() const
    {
        const float cosPitch = std::cos(m_pitch);
        return DirectX::XMVectorSet(cosPitch * std::sin(m_yaw), std::sin(m_pitch), cosPitch * std::cos(m_yaw), 0.0f);
    }

    DirectX::XMVECTOR Right() const
    {
        return DirectX::XMVectorSet(std::cos(m_yaw), 0.0f, -std::sin(m_yaw), 0.0f);
    }

    DirectX::XMMATRIX ViewMatrix() const
    {
        return DirectX::XMMatrixLookToLH(DirectX::XMLoadFloat3(&m_position), Forward(),
                                         DirectX::XMVectorSet(0.0f, 1.0f, 0.0f, 0.0f));
    }

    DirectX::XMFLOAT3& Position() { return m_position; }
    const DirectX::XMFLOAT3& Position() const { return m_position; }
    float Yaw() const { return m_yaw; }
    float Pitch() const { return m_pitch; }

private:
    static float ClampPitch(float pitch)
    {
        // 真上・真下を向くと「上方向」が決まらなくなるので、少し手前で止める
        const float limit = DirectX::XMConvertToRadians(89.9f);
        return std::clamp(pitch, -limit, limit);
    }

    DirectX::XMFLOAT3 m_position = { 0.0f, 0.0f, 0.0f };
    float m_yaw = 0.0f;
    float m_pitch = 0.0f;
};
