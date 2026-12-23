#pragma once

// Gate for the D3D12 exposure scan (DlssNr_ExposureScan.cpp): prevents adopting foreign game UAVs or
// recording per-frame D3D12 copy commands when neither explicit Scan (WhitePointSource == 2 or
// ScanExposure) nor opt-in AutoExposureSearch (under Auto white-point) is active.
// Avoids DRED/GPU hangs (such as FF7 Rebirth / UE5 transient heaps) when the scan output is never consumed.

namespace DlssNrExposureScanGate
{
inline constexpr bool Wanted(bool nrEnabled, bool scanRequested, bool autoWhitePointSelected = false,
                             bool autoExposureSearchEnabled = false)
{
    return nrEnabled && (scanRequested || (autoWhitePointSelected && autoExposureSearchEnabled));
}
} // namespace DlssNrExposureScanGate
