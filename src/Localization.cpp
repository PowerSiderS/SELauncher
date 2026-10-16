/*
 * Localization.cpp
 *
 * One table per language. Strings are UTF-8; the project compiles with /utf-8
 * so the literals are stored verbatim and RmlUi consumes them as-is.
 */
#include "Localization.h"

namespace se {

namespace {

const UiStrings kEnglish = {
	"Home",
	"Updates",
	"Settings",

	"Counter-Strike: Source, rebuilt with weapons, maps and features you will not find in the original game.",
	"APPID",
	"RESOLUTION",
	"CLIENT",

	"Updates",
	"Release history, newest first. Pick a date to read what changed.",
	"Settings",
	"Configure how the game starts.",
	"Save changes",

	"Display",
	"Graphics",
	"Game",
	"Advanced",

	"Resolution presets",
	"Custom resolution",
	"DirectX level",
	"Language",
	"Install folder",
	"Extra launch arguments",

	"Enable developer console",
	"Launch Game As Windowed",
	"Use custom resolution",
	"pixels",

	"Background",
	"Photo",
	"Video",
	"Background sound",
	"Video file",

	"PLAY NOW",
	"PLEASE WAIT",
	"Version",

	"Join Our Discord For Updates And Giveaways",
	"Join Our Telegram To Get Support",

	"Preparing...",
	"Check Launcher Update",
	"Checking Game Updates",
	"Everything is up to date - ready to play",
	"Some updates could not be applied - see the Updates tab",
	"Settings saved",
	"Downloading",
	"Updating Launcher",
	"Updating Game Files",
	"Please Wait! Game is launching now",
	"Game is running",

	"Background video unavailable - showing photo",

	"Launcher",
	"Game",
	"available to install",
	"installing automatically",
	"installed",
	"No update data available.",
	"NEW",

	"Source Advanced Setup",
	"Choose where the game is installed",
	"The game files will be downloaded into this folder on first launch.",
	"Install folder",
	"Browse...",
	"Install",
	"Quit",
	"Create a \"Source Advanced\" desktop shortcut",
	"The game will be downloaded into this folder.",
	"Free space: ",
	"Please choose a writable folder.",
	"Not enough free space to install the launcher.",
	"Installing...",
	"Installer files are missing. Please re-download the setup.",
};

const UiStrings kChinese = {
	"主页",
	"更新",
	"设置",

	"《反恐精英：起源》，重制了原版中没有的武器、地图与特性。",
	"应用 ID",
	"分辨率",
	"客户端",

	"更新",
	"发布历史，最新在前。选择日期查看改动内容。",
	"设置",
	"配置游戏的启动方式。",
	"保存更改",

	"显示",
	"图形",
	"游戏",
	"高级",

	"分辨率预设",
	"自定义分辨率",
	"DirectX 级别",
	"语言",
	"安装目录",
	"额外启动参数",

	"启用开发者控制台",
	"以窗口模式启动游戏",
	"使用自定义分辨率",
	"像素",

	"背景",
	"图片",
	"视频",
	"背景声音",
	"视频文件",

	"立即开始",
	"请稍候",
	"版本",

	"加入我们的 Discord 获取更新与抽奖",
	"加入我们的 Telegram 获取支持",

	"准备中...",
	"正在检查启动器更新",
	"正在检查游戏更新",
	"已是最新版本 - 可以开始游戏",
	"部分更新无法应用 - 请查看“更新”标签页",
	"设置已保存",
	"正在下载",
	"正在更新启动器",
	"正在更新游戏文件",
	"请稍候！游戏正在启动",
	"游戏正在运行",

	"背景视频不可用 - 正在显示图片",

	"启动器",
	"游戏",
	"可安装",
	"已安装",
	"暂无更新数据。",
	"新",

	"Source Advanced 安装",
	"选择游戏安装位置",
	"游戏文件将在首次启动时下载到此文件夹。",
	"安装目录",
	"浏览...",
	"安装",
	"退出",
	"在桌面创建“Source Advanced”快捷方式",
	"游戏将下载到此文件夹。",
	"可用空间：",
	"请选择一个可写入的文件夹。",
	"可用空间不足以安装启动器。",
	"正在安装...",
	"缺少安装文件，请重新下载安装程序。",
};

const UiStrings kPortuguese = {
	"Início",
	"Atualizações",
	"Definições",

	"Counter-Strike: Source, reconstruído com armas, mapas e funcionalidades que não encontras no jogo original.",
	"APPID",
	"RESOLUÇÃO",
	"CLIENTE",

	"Atualizações",
	"Histórico de versões, mais recentes primeiro. Escolhe uma data para ver o que mudou.",
	"Definições",
	"Configura como o jogo é iniciado.",
	"Guardar alterações",

	"Ecrã",
	"Gráficos",
	"Jogo",
	"Avançado",

	"Resoluções predefinidas",
	"Resolução personalizada",
	"Nível DirectX",
	"Idioma",
	"Pasta de instalação",
	"Argumentos de arranque extra",

	"Ativar consola de programador",
	"Iniciar jogo em janela",
	"Usar resolução personalizada",
	"píxeis",

	"Fundo",
	"Foto",
	"Vídeo",
	"Som de fundo",
	"Ficheiro de vídeo",

	"JOGAR",
	"AGUARDA",
	"Versão",

	"Junta-te ao nosso Discord para atualizações e sorteios",
	"Junta-te ao nosso Telegram para suporte",

	"A preparar...",
	"A verificar atualização do lançador",
	"A verificar atualizações do jogo",
	"Tudo atualizado - pronto para jogar",
	"Algumas atualizações não foram aplicadas - vê o separador Atualizações",
	"Definições guardadas",
	"A transferir",
	"A atualizar o lançador",
	"A atualizar ficheiros do jogo",
	"Aguarda! O jogo está a iniciar",
	"O jogo está a correr",

	"Vídeo de fundo indisponível - a mostrar foto",

	"Lançador",
	"Jogo",
	"disponível para instalar",
	"a instalar automaticamente",
	"instalado",
	"Sem dados de atualização.",
	"NOVO",

	"Configuração do Source Advanced",
	"Escolhe onde o jogo é instalado",
	"Os ficheiros do jogo serão transferidos para esta pasta no primeiro arranque.",
	"Pasta de instalação",
	"Procurar...",
	"Instalar",
	"Sair",
	"Criar um atalho \"Source Advanced\" no ambiente de trabalho",
	"O jogo será transferido para esta pasta.",
	"Espaço livre: ",
	"Escolhe uma pasta gravável, por favor.",
	"Não há espaço livre suficiente para instalar o inicializador.",
	"A instalar...",
	"Faltam os ficheiros do instalador. Transfere a configuração novamente.",
};

const UiStrings kRussian = {
	"Главная",
	"Обновления",
	"Настройки",

	"Counter-Strike: Source, пересобранный с новым оружием, картами и возможностями, которых нет в оригинале.",
	"APPID",
	"РАЗРЕШЕНИЕ",
	"КЛИЕНТ",

	"Обновления",
	"История версий, сначала новые. Выбери дату, чтобы прочитать изменения.",
	"Настройки",
	"Настрой запуск игры.",
	"Сохранить",

	"Экран",
	"Графика",
	"Игра",
	"Дополнительно",

	"Разрешения",
	"Своё разрешение",
	"Уровень DirectX",
	"Язык",
	"Папка установки",
	"Доп. параметры запуска",

	"Включить консоль разработчика",
	"Запускать игру в окне",
	"Использовать своё разрешение",
	"пикселей",

	"Фон",
	"Фото",
	"Видео",
	"Звук фона",
	"Видеофайл",

	"ИГРАТЬ",
	"ПОДОЖДИТЕ",
	"Версия",

	"Заходи в наш Discord за обновлениями и розыгрышами",
	"Заходи в наш Telegram за поддержкой",

	"Подготовка...",
	"Проверка обновления лаунчера",
	"Проверка обновлений игры",
	"Всё обновлено — можно играть",
	"Некоторые обновления не удалось применить — см. вкладку «Обновления»",
	"Настройки сохранены",
	"Загрузка",
	"Обновление лаунчера",
	"Обновление файлов игры",
	"Подождите! Игра запускается",
	"Игра запущена",

	"Фоновое видео недоступно — показываю фото",

	"Лаунчер",
	"Игра",
	"доступно для установки",
	"установлено",
	"Нет данных об обновлениях.",
	"НОВОЕ",

	"Установка Source Advanced",
	"Выбери папку, куда установить игру",
	"Файлы игры будут скачаны в эту папку при первом запуске.",
	"Папка установки",
	"Обзор...",
	"Установить",
	"Выйти",
	"Создать ярлык \"Source Advanced\" на рабочем столе",
	"Игра будет скачана в эту папку.",
	"Свободно: ",
	"Выбери папку, доступную для записи.",
	"Недостаточно свободного места для установки лаунчера.",
	"Установка...",
	"Файлы установщика отсутствуют. Скачай установщик заново.",
};

const UiStrings kTable[kLanguageCount] = { kEnglish, kChinese, kPortuguese, kRussian };

} // namespace

int LanguageIndex(const std::string& code)
{
	for (int i = 0; i < kLanguageCount; ++i)
	{
		if (code == kLanguageCodes[i])
			return i;
	}
	return 0;
}

const UiStrings& StringsFor(const std::string& code)
{
	return kTable[LanguageIndex(code)];
}

} // namespace se
