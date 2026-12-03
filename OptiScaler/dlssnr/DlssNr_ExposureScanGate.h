#pragma once

// Gate for the D3D12 exposure scan (DlssNr_ExposureScan.cpp): prevents adopting foreign game UAVs or
// recording per-frame D3D12 copy commands when neither ScanExposure nor Scan white-point is active
// (avoids DRED/GPU hangs such as FF7 Rebirth when the scan output is never consumed).

namespace DlssNrExposureScanGate
{
inline constexpr bool Wanted(bool nrEnabled, bool scanRequested)
{
    return nrEnabled && scanRequested;
}
} // namespace DlssNrExposureScanGate
