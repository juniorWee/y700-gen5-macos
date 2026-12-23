# Sourced by the image builds. This tablet's own serial numbers (local/identity, made up once, private) stand in board.toml only while an image is
# built: the ones in the repository are shared by every port that started from UniXNU-wuji, and Apple's services tell machines apart by them.
IDENTITY=$L/local/identity BOARD=$L/src/UniXNU-baldur/board.toml
[ -s "$IDENTITY" ] || (umask 077; mkdir -p "$L/local"; python3 -I -c '
import secrets
a = "0123456789ABCDEFGHJKLMNPQRSTUVWXYZ"
print("Y7" + "".join(secrets.choice(a) for _ in range(8)), "Y7" + "".join(secrets.choice(a) for _ in range(15)))' > "$IDENTITY")
read -r SERIAL MLB < "$IDENTITY"
grep -qx 'serial-number = "DLXWUJI00001"' "$BOARD" && grep -qx 'mlb-serial-number = "DLX00000000WUJI01"' "$BOARD" || { echo "board.toml: other serial numbers than expected"; exit 1; }
trap 'sed -i "" -e "s/^serial-number = .*/serial-number = \"DLXWUJI00001\"/" -e "s/^mlb-serial-number = .*/mlb-serial-number = \"DLX00000000WUJI01\"/" "$BOARD"' EXIT
sed -i '' -e "s/^serial-number = .*/serial-number = \"$SERIAL\"/" -e "s/^mlb-serial-number = .*/mlb-serial-number = \"$MLB\"/" "$BOARD"
