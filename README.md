# Easy To Code (.etc)

    etc check <folder>      # errors dhundo
    etc manifest <folder>   # AndroidManifest.xml dekho
    etc build <folder>      # APK (Android SDK + NDK chahiye)

## Project

    config.etc   app naam, package, version, icon, start screen, permissions
    main.etc     sirf load lines (ya logic)
    src/         screens aur styles
    assets/      app-icon.png, icons/, fonts/, data/

## Files load karna

    load "src/home.etc"
    load folder "src"
    font title = "fonts/ab.otf"
    icon search = "icons/search.svg"
    data quotes = "data/quotes.json"

Asset path `assets/` ke andar se likhte hain. File na mile to build rukta hai.

## Permissions

photos, videos, music, camera, mic, location, internet, vibrate, notifications,
ya poora naam: android.permission.NFC

## v0.3 me naya

Photos permission popup, photo grid, scroll, All/Camera filter, splash animation
(`start`/`animate`, `slide`, `fade`). Liked, full screen viewer aur search abhi nahi.

## v0.2 me kya hai

Screen par: text, button, image, input ka box, row/column, style, gradient,
`wait` ke baad screen badalna, aur `for each` wale buttons me tap se selection.

Abhi nahi: photos, grid, typing, animation, shadow, border, permission popup,
baaki logic aur `rem.`.

Signing: apni key ke liye ETC_KEYSTORE aur ETC_KEYSTORE_PASSWORD set karo.
