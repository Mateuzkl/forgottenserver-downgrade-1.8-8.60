# Emisor de voz de Fonticak

## Activar

Se requiere LiveKit accesible mediante WSS y su API HTTPS en el mismo host. Para la prueba en la propia máquina se admite ws://127.0.0.1 con puerto. El emisor usa Node 22 o superior sin dependencias npm. No se ejecuta en los equipos de los jugadores.

1. Crea una carpeta privada fuera de los dos repositorios. Da acceso solo a las cuentas de servicio de TFS y del emisor. Usa una carpeta distinta por mundo. Los archivos de intercambio incluyen permisos temporales. No los publiques ni los incluyas en copias de seguridad.
2. Define FONTICAK_VOICE_DIR en ambos procesos con la ruta absoluta de esa carpeta. Solo en el proceso del emisor define LIVEKIT_URL, LIVEKIT_API_KEY y LIVEKIT_API_SECRET desde el gestor de secretos del servidor. Nunca pongas los valores en scripts, argumentos de línea de comandos ni archivos versionados.
3. En el backend ejecuta node tools/voice/issuer.mjs como servicio supervisado. Inicia TFS con el nuevo entorno y los scripts actualizados. No se requieren cambios de base de datos ni recompilar TFS. El script no se activa sin FONTICAK_VOICE_DIR.
4. Prueba dos personajes en el cliente actualizado. Tras iniciar sesión, abre Voice Chat, crea un grupo e invita al segundo personaje por su nombre. Prueba rechazar, volver a invitar, aceptar, salir y expulsar. Comprueba además que no regrese al grupo privado al reconectar.

## Autorización

TFS gestiona el estado de la sesión y obtiene el GUID del jugador conectado. El cliente envía una acción y un nombre opcional en 0x4E. No elige identidad ni nombre de sala. El mensaje extendido 154 lleva el estado del panel y el 155 transporta un permiso temporal directamente a la DLL del cliente. Solo el líder invita o expulsa. El grupo admite 12 integrantes y las invitaciones vencen en un minuto. Al desconectarse del juego se pierde la pertenencia y se transfiere el liderazgo si hay miembros restantes. Perder solo la conexión de voz no elimina al integrante del grupo.

El emisor lee roster.json, genera nombres de sala aleatorios y permisos de micrófono y escucha limitados a una sala. TFS comprueba la revisión y la pertenencia antes de reenviar cada permiso. Se renuevan cada 10 segundos y vencen en 25 segundos. La DLL corta la sesión si pasan 30 segundos sin autorización. La carpeta de intercambio es una frontera de confianza. Usa un volumen local con permisos restringidos, relojes sincronizados y una única instancia de cada proceso.

Al expulsar, TFS retira el permiso y cambia la sala del resto del grupo. El emisor pide eliminar la sala anterior por la API de LiveKit y reintenta si falla. Esto puede provocar una pausa breve. En instalaciones autogestionadas un JWT ya emitido puede seguir siendo válido para la sala antigua hasta que venza. No autoriza la sala nueva. El corte remoto depende del sondeo del emisor (100 ms), de TFS (250 ms) y de la disponibilidad de los servicios. Si no hay comunicación con el backend no hay garantía de expulsión instantánea.

## Pruebas

    lua tools/voice/test_groups.lua
    node --check tools/voice/issuer.mjs

El primer comando simula las APIs de TFS, incluyendo invitaciones, caducidad, rechazo, expulsión, permisos retrasados, retorno y desconexión. Para comprobar la interacción real se necesitan dos personajes conectados al servidor de pruebas. Evita registrar paquetes o compartir trazas de red que contengan permisos.
