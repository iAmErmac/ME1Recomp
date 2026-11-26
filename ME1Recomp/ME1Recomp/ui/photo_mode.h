#pragma once
// Desktop photo mode overlay and camera controls.

namespace me1::ui
{
    // On or off, at the game's next frame (if it can be on there: in exploration or
    // combat). Any thread.
    void TogglePhotoMode();

    // Between photo mode and its overlay.
    namespace photo
    {
        // The camera as the overlay sets it (read on the game thread).
        struct CameraSettings
        {
            double fov = 0;   // horizontal degrees at 16:9
            double roll = 0;  // degrees, clockwise
            double speed = 1; // times the fly camera's own
        };
        CameraSettings GetCameraSettings();
        // Whether the overlay asked for the camera to go back to where photo mode
        // started (once).
        bool TakeResetRequest();

        // Shown when photo mode is on, closed when it's off (from the game thread).
        // `fov` is the starting field of view (horizontal degrees at 16:9).
        void ShowOverlay(double fov);
        void CloseOverlay();
    }
}
