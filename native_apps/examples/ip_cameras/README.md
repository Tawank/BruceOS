# IP Cameras

Watch public webcams on BruceOS: a native ELF app that shows camera
pictures full screen and refreshes them.

```bash
python3 native_apps/tools/build_apps.py --target elf --idf-target esp32s3 --app ip_cameras
```

Copy `native_apps/examples/ip_cameras_esp32s3.elf` to `/apps` on the device.

## Using it

- Pick a camera from the list to watch it. The top shows its name and its
  place in the list. The bottom shows when the picture was fetched, or
  `LIVE` and the frame rate for a stream.
- Left/Right (or Up/Down, or the encoder) step to the previous/next camera.
  Select fetches the picture again, and Back returns to the list. On a
  touchscreen, tap the left third, the right third, or the middle.
- Snapshot ip_cameras are fetched again every 30 seconds. After a failure, or
  when a stream ends, the app retries after 5 seconds.
- **Add camera** asks for an address and a name. Long-press one of your own
  ip_cameras to remove it.

## IP Cameras

The built-in ip_cameras are ones their owners publish for everyone:

- [foto-webcam.eu](https://www.foto-webcam.eu/) in the Alps.
- [TOPR](https://pogoda.topr.pl/) in the Tatras.
- The [Hong Kong Observatory](https://www.hko.gov.hk/).
- [WSDOT](https://wsdot.com/travel/real-time/ip_cameras) in Washington state.

Your own ip_cameras are kept as `ip_cameras.txt` in the app's folder,
`/appdata/<app file name>/` (e.g. `/appdata/ip_cameras_esp32s3/`), one `Name|URL`
per line. You can edit it in the WebUI too. The address may be:

- **A JPEG or PNG snapshot:** a picture the camera renews, e.g.
  `http://camera/snapshot.jpg`.
- **An MJPEG stream:** `multipart/x-mixed-replace`, as from
  `/axis-cgi/mjpg/video.cgi` or ESP32-CAM's `:81/stream`. When the device
  falls behind, the app shows the newest frame and skips the older ones.

A picture can be up to 1.5 MB, and it is scaled to fit the screen.
Progressive JPEGs work, but they decode more slowly. The app does not
support RTSP, HLS or other video formats, nor ip_cameras that need a login.
