================================================================================
ÖNEMLİ: IMGUI DOSYALARINI İNDİRMEK İÇİN
================================================================================

Projenin derlenmesi için ImGui'nin TAM kaynak kodunu indirmen gerekiyor.

ADIMLAR:

1. https://github.com/ocornut/imgui adresine git
2. Yeşil "Code" butonuna tıkla ve "Download ZIP" seç
3. ZIP dosyasını aç
4. İçindeki "imgui" klasörünü bul
5. O klasördeki TÜM dosyaları kopyala:
   - imgui.h
   - imgui.cpp
   - imgui_draw.cpp
   - imgui_tables.cpp
   - imgui_widgets.cpp
   - imgui_internal.h  <-- ÇOK ÖNEMLİ!
   - imconfig.h
   - imstb_rectpack.h
   - imstb_textedit.h
   - imstb_truetype.h
   - imgui_impl_win32.h
   - imgui_impl_win32.cpp
   - imgui_impl_dx9.h
   - imgui_impl_dx9.cpp

6. Bu dosyaları C:\Users\EVON\Desktop\imgui\lib\ klasörüne kopyala

7. Eğer "examples" klasörü varsa, oradan da backend dosyalarını alabilirsin

ÖNEMLİ: imgui_internal.h dosyası placeholder değil, GERÇEK dosya olmalı!

================================================================================

