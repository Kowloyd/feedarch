# Instalacija

FEEDARCH je u Ableton Liveu pod "Plug-ins > VST3", a u Logicu pod "Audio FX > Audio Units > FEEDARCH".
Stavi ga na audio kanal ili na send. Kreni tiho: ovo je feedback.

## Mac

1. Raspakuj `FEEDARCH-Mac.zip`.
2. U Finderu izaberi Go > Go to Folder i upiši `~/Library/Audio/Plug-Ins`.
3. Prebaci `FEEDARCH.component` u folder `Components` (Logic, a može i Ableton).
4. Prebaci `FEEDARCH.vst3` u folder `VST3` (Ableton).
5. Plugin nije potpisan Apple certifikatom, pa ga Mac prvi put blokira. Otvori Terminal i upiši:

       xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/Components/FEEDARCH.component
       xattr -dr com.apple.quarantine ~/Library/Audio/Plug-Ins/VST3/FEEDARCH.vst3

6. Ponovo pokreni Logic ili Ableton.

## Windows

1. Raspakuj `FEEDARCH-Windows.zip`.
2. Prebaci cijeli `FEEDARCH.vst3` u `C:\Program Files\Common Files\VST3`.
3. U Abletonu uključi Options > Preferences > Plug-Ins > "Use VST3 Plug-In System Folders" i pritisni Rescan.
