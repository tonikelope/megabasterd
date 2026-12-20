# Shared by the native Linux and macOS launchers. Compatible with Bash 3.2.
prepare_desktop_environment() {
    local name
    while IFS= read -r name; do
        case "$name" in
            MB2_TEST_NATIVE_CREDENTIAL_VAULT)
                if [[ $1 == linux ]]; then continue; fi ;;
            MB2_TEST_*) ;;
            QT_*|QML_*|QML2_*|QSG_*|CTEST_*|MB2_DESKTOP_CAPTURE_DIR|MB2_STARTUP_CAPTURE)
                unset "$name"
                continue ;;
            *) continue ;;
        esac
        echo "Unset $name before running local desktop tests." >&2
        return 1
    done < <(compgen -e)
    unset PYTHONHOME PYTHONPATH
}

prepare_desktop_python() {
    local venv="$1/venv"
    # Interrupted venv creation can leave a runnable interpreter without pip.
    if ! "$venv/bin/python" -I -c 'import pip, sys; sys.exit(sys.version_info[:2] != (3, 12) or sys.prefix == sys.base_prefix)' 2>/dev/null; then
        python3 -I -m venv "$venv"
    fi
    "$venv/bin/python" -I -c 'import pip, sys; sys.exit(sys.prefix == sys.base_prefix)' || {
        echo "Private Python environment unavailable in $venv." >&2
        return 1
    }
    export PATH="$venv/bin:$PATH"
    export PIP_DISABLE_PIP_VERSION_CHECK=1
    python -I -m pip install --quiet cmake==3.31.6 ninja==1.13.2 aqtinstall==3.3.0 pycryptodome==3.23.0
    python -I -c 'import aqt; from Crypto.Cipher import AES'
}
