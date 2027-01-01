#!/usr/bin/env bash
# Linux runner. Only dependency archives and the pre-mpv prefix may be cached.
set -euo pipefail
root=$(cd "$(dirname "$0")/../.." && pwd)
work=$root/build/arm64
android=$work/android
scripts=$android/buildscripts
prefix=$scripts/prefix/arm64
abi=arm64-v8a

if [[ ${1:-} == prepare ]]; then
    python -I "$root/tools/deps.py" "$work" --android
fi
source "$scripts/include/depinfo.sh"
ndk=$scripts/sdk/android-ndk-$v_ndk
build_tools=$ANDROID_HOME/build-tools/$v_sdk_build_tools
export GIT_CEILING_DIRECTORIES="$scripts/deps"

stage_apk() {
    [[ $# == 1 && -f $1 ]] || { echo "Expected one universal APK" >&2; exit 1; }
    "$build_tools/apksigner" verify "$1"
    python -I "$root/tools/check_android.py" "$ndk" "$1" --stage "$work/artifacts/apk"
}

case ${1:-} in
    prepare)
        # Use the hosted runner's SDK and pre-accepted Android licenses.
        "$ANDROID_HOME/cmdline-tools/latest/bin/sdkmanager" \
            --sdk_root="$ANDROID_HOME" --install "platforms;android-$v_sdk_platform" \
            "build-tools;$v_sdk_build_tools" "ndk;$v_ndk_n"
        mkdir -p "$scripts/sdk"
        ln -s "$ANDROID_HOME" "$scripts/sdk/android-sdk-linux"
        ln -s "$ANDROID_HOME/ndk/$v_ndk_n" "$ndk"
        grep -F "$v_ndk_n" "$ndk/source.properties"
        test -L "$android/app/src/main/jniLibs"
        ;;
    dependencies)
        python -I "$root/tools/deps.py" "$work" --android-deps
        cd "$scripts"
        ./buildall.sh --arch arm64 --only-deps mpv
        ;;
    build)
        # Keep the local build command usable without signing credentials.
        case ${2-debug} in
            release) task=assembleAllstorageRelease ;;
            debug) task=assembleAllstorageDebug ;;
            *) echo "Expected release or debug" >&2; exit 2 ;;
        esac
        deko=$(jq -er .dekophony "$work/paths.json")
        ac4ims=$(jq -er .ac4ims "$work/paths.json")
        ac4ajoc=$(jq -er .ac4ajoc "$work/paths.json")
        cmake -S "$root/fork/native" -B "$work/deko-build" -G Ninja -DDEKOPHONY_SOURCE="$deko" \
            -DAC4IMS_SOURCE="$ac4ims" -DAC4AJOC_SOURCE="$ac4ajoc" \
            -DCMAKE_TOOLCHAIN_FILE="$ndk/build/cmake/android.toolchain.cmake" \
            -DANDROID_ABI="$abi" -DANDROID_PLATFORM=android-23 -DANDROID_STL=c++_shared \
            -DCMAKE_BUILD_TYPE=Release -DCMAKE_LIBRARY_OUTPUT_DIRECTORY="$work/deko-build/lib" \
            -DDEKOPHONY_BUILD_TESTS=OFF -DDEKOPHONY_BUILD_DEVTOOLS=OFF
        cmake --build "$work/deko-build" --target dekophony_core mpv_joc_eac3 --parallel 4
        runtime=("$work/deko-build/lib/"libdekophony_*.so "$work/deko-build/lib/libmpv_joc_eac3.so")
        cp -R "$deko/include/." "$prefix/include/"
        cp "$root/fork/files/audio/decode/joc_ims.h" "$prefix/include/"
        cp "${runtime[@]}" "$prefix/lib/"
        (cd "$scripts" && ./buildall.sh --arch arm64 -n mpv)
        cd "$android"
        export ANDROID_NDK_ROOT="$ndk"
        PREFIX32="" PREFIX64="$prefix" PREFIX_X86="" PREFIX_X64="" \
            "$ndk/ndk-build" -C app/src/main -j4
        printf 'ndkVersion=%s\nndkRoot=%s\n' "$v_ndk_n" "$ndk" > ndk.properties
        printf 'sdk.dir=%s\n' "$ANDROID_HOME" > local.properties
        libs=app/src/main/libs/$abi
        cp "$prefix/lib/"lib{mpv,avcodec,avdevice,avfilter,avformat,avutil,swresample,swscale}.so "$libs/"
        cp "${runtime[@]}" "$libs/"
        cp "$ndk/toolchains/llvm/prebuilt/linux-x86_64/sysroot/usr/lib/aarch64-linux-android/libc++_shared.so" "$libs/"
        python -I "$root/tools/check_android.py" "$ndk" "$libs" --stage "$work/artifacts/native"
        ./gradlew --no-daemon --stacktrace "$task"
        if [[ $task == assembleAllstorageDebug ]]; then
            shopt -s nullglob
            stage_apk app/build/outputs/apk/allstorage/debug/*universal*debug.apk
        fi
        ;;
    sign)
        # CI provides the repository secrets only for this step, after Gradle exits.
        : "${ANDROID_KEYSTORE_BASE64:?Missing Android signing keystore}"
        : "${ANDROID_KEYSTORE_PASSWORD:?Missing keystore password}"
        : "${ANDROID_KEY_ALIAS:?Missing signing alias}"
        : "${ANDROID_KEY_PASSWORD:?Missing signing key password}"
        shopt -s nullglob
        apks=("$android"/app/build/outputs/apk/allstorage/release/*universal*release-unsigned.apk)
        [[ ${#apks[@]} == 1 ]] || { echo "Expected one unsigned universal release APK" >&2; exit 1; }
        unsigned=${apks[0]}
        signed=${unsigned%-unsigned.apk}.apk
        (
            umask 077
            keystore=$(mktemp "${RUNNER_TEMP:-${TMPDIR:-/tmp}}/mpv-joc.XXXXXXXX")
            trap 'rm -f -- "$keystore"' EXIT
            printf '%s' "$ANDROID_KEYSTORE_BASE64" | base64 --decode > "$keystore"
            unset ANDROID_KEYSTORE_BASE64
            "$build_tools/apksigner" sign --ks "$keystore" --ks-type PKCS12 \
                --debuggable-apk-permitted false \
                --ks-key-alias "$ANDROID_KEY_ALIAS" --ks-pass env:ANDROID_KEYSTORE_PASSWORD \
                --key-pass env:ANDROID_KEY_PASSWORD --out "$signed" "$unsigned"
        )
        unset ANDROID_KEYSTORE_BASE64 ANDROID_KEYSTORE_PASSWORD ANDROID_KEY_ALIAS ANDROID_KEY_PASSWORD
        stage_apk "$signed"
        ;;
    *) echo "Usage: bash fork/tools/android.sh prepare|dependencies|build [debug|release]|sign" >&2; exit 2 ;;
esac
