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

## v0.1 me kya hai

Ho gaya: project loading, indentation parser, screen/asset checks, manifest, APK,
start screen ka background colour.

Abhi nahi: logic, text, buttons, layout, animation, runtime permission popup,
fonts/SVG ka use.

Signing: apni key ke liye ETC_KEYSTORE aur ETC_KEYSTORE_PASSWORD set karo.
