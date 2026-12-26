[`English`](English/README.md)

# BakerChat · 
基于《明日方舟：终末地》世界观的 AI 角色聊天应用。
**本地运行 · API Key 加密存储 · 直连 Agnes API**


---

## 对话内容由AI生成，开发团队不保证生成内容质量

---
## 快速开始

### 1. 获取 API Key
访问您的模型提供商的API开放平台，**注册/登录** 您的账号，获取API key（API密钥），本产品内置支持的API平台如下：
| 模型提供商 | API开发平台网址 | 默认模型 |
| --- | --- | --- |
| deepseek | https://platform.deepseek.com/ | deepseek-flash |
| Agnes | https://www.agnes-ai.cn/（国内站） | agnes-2.5-flash（免费模型）|
| Kimi (Moonshot) | https://platform.kimi.ai/ | kimi-k3.1-pro |
| 硅基流动 |https://cloud.siliconflow.cn/（国内站） |deepseek-ai/DeepSeek-V4.1-Flash |
| 通义千问 (DashScope) | https://www.aliyun.com/product/bailian | qwen-plus |
| 自定义（OpenAI 兼容） |需自行提供 |需自行提供|


用户下载本产品将自行提供模型所消耗费用，本产品将不进行二次收费


### 2. 运行

双击 `BakerChat.exe`。

- **首次运行**：自动打开浏览器到配置页面 `http://127.0.0.1:8000/setup`
- **输入 API Key** → 选择服务商→选择服务区（推荐 `.cn 国区`）→ 选择模型（推荐 `agnes-2.5-flash`）
- **点击"验证并保存"** → 保存成功自动跳转到聊天界面
- **之后每次运行**：直接进入聊天界面

### 3. 开始聊天

- 左侧选择一位角色（共 67 位），也可以建「群聊」让多位角色一起聊
- 底部输入框输入消息
- AI 会以该干员的口吻回复

---

## 功能

- ✅ 67 位角色，各有独立的角色提示词（新增「共和国之光」15 位科技人物：钱学森、邓稼先、袁隆平、屠呦呦、李四光、黄旭华、华罗庚、侯德榜、王选、竺可桢、茅以升、陈景润、于敏、南仁东、黄大年）
- ✅ 角色分组：侧栏按组折叠，可新建分组、改名、拖拽成员，默认展开组可多选
- ✅ 「共和国之光」彩蛋分组：仅在本机时间 10/1–10/7 显示，五星红旗背景；在「设置 → 关于」连点版本号 8 次可解锁调试
- ✅ 设置 → 关于：Bug/意见反馈（本地生成可复制文本 + 打开 GitHub Issue）
- ✅ 首次配置页「先体验一次」：选角色、可多轮、不保存历史、每台电脑限一次（作者 Key 待提供后启用）
- ✅ 已加入《时々ボソッとロシア語でデレる隣のアーリャさん》联动角色：艾莉莎、久世政近、剑崎统也、周防有希、君嶋绫乃、更科茅咲、玛利亚
- ✅ 已加入「模型之家」AI 娘化角色：Claude娘、GPT娘、大肥鱼（DeepSeek）、Gemini娘、Kimi娘、通义千问娘
- ✅ 群聊模式：多角色同场，支持轮流 / 加权 / 智能 / 指定四种发言方式与 @ 点名
- ✅ 省 token：群聊选人交给轻量「主持人」模型，只喂最近 12 条消息 + 角色名字/一句话简介
- ✅ 记忆隔离：群聊里每个角色只看本群记录，看不到你与其它角色的私聊
- ✅ 完整的对话上下文（多轮记忆）
- ✅ API Key 加密存储在 `config/settings.dat`，不会上传
- ✅ 完全本地运行，数据不离开你的电脑
- ✅ 使用原版 `chat.peilika.beer` 最新版前端 UI（2026-12 同步：启动动画、角色头像、表情、设置面板等完整效果）

---

## 目录说明

```
BakerChat/
├── BakerChat.exe          主程序
├── prompts/               角色提示词（67 个 .md）
│   ├── _default.txt       可选：默认提示词（找不到角色时用）
│   ├── _rules.txt         可选：通用规则（追加到所有角色后）
│   └── {角色名}.md        每个角色的提示词
├── web/                   前端文件（原版 UI）
└── config/                配置目录（首次运行自动创建）
    └── settings.dat       加密的 API Key
```

### 英文版目录（English Edition）

仓库根目录的 [`English/`](English/README.md) 是完整自包含的英文版：

```
English/
├── BakerChat/             英文版源码（C++ 后端 + 51 个英文提示词）
├── dist/                  英文版构建产物（BakerChat.exe + web/ + prompts/）
├── BakerChat-release/     英文版发行包（含 BakerChat.zip）
├── BakerChat.sln / BakerChat.iss / pack.bat / pacong.spec / LICENSE
└── README.md              英文版说明
```

英文版说明：[English/README.md](English/README.md)；英文仓库说明：[README.en.md](README.en.md)。

---

## 自定义

### 修改角色提示词

直接编辑 `prompts\{角色名}.md`，保存后**重启程序**生效。

### 添加通用规则

创建 `prompts\_rules.txt`，内容会追加到**所有**角色提示词后面。
例如统一要求角色回复带括号描写：

```
### 回复风格规则
1. 每条回复必须包含括号内的描写，如(挑眉)、(指尖敲了敲桌面)
2. 台词约占三分之二，描写约占三分之一
3. 禁止只输出括号描写而没有台词
```

### 换模型

编辑 `config/settings.dat` 需要重新配置。可以删除它，重启程序会重新弹出 `/setup` 页面。

---

## 常见问题

**Q: 提示"尚未配置 API Key"？**
A: 访问 [http://127.0.0.1:8000/setup](http://127.0.0.1:8000/setup) 配置。

**Q: 回复很慢/失败？**
A: 检查网络能访问 `api.agnes-ai.cn`。可以先用命令行测试：
```
curl -H "Authorization: Bearer 你的Key" https://api.agnes-ai.cn/v1/models
```

**Q: 端口 8000 被占用？**
A: 编辑 `src/main.cpp` 改端口，重新编译。

**Q: 怎么卸载？**
A: 删除整个文件夹即可。没有注册表、没有系统目录写入。
**Q: 杀毒软件报毒？**
A: 这是误报（False Positive），原因如下：
- 本地配置使用加密存储（行为特征类似勒索软件）
- 程序使用 HTTP 请求调用 AI API
- 编译产物未进行代码签名

所有源码均可自行审阅，无任何后门、无数据外传。
如有疑虑，请自行编译或添加信任。

提交误报：
- 微软：https://www.microsoft.com/en-us/wdsi/filesubmission
---

## 免责声明

- 本工具为**第三方同人作品**，与鹰角网络、终末地官方无关
- 使用的角色立绘、世界观设定版权归鹰角网络所有
- **仅供学习交流**
- 使用产生的任何后果由使用者自行承担

---

## 开源

本项目基于原作者 [NCreeper233/endfield-baker-chat](https://github.com/NCreeper233/endfield-baker-chat) 的前端资源构建。

C++ 本地版源码："工作目录\BakerChat\src"目录下
前端资源源码版权归属原作者哔哩哔哩UP主@Nuclear_Creeper（NCreeper233/endfield-baker-chat）所有。

---

## 更新
本项目将于原作者项目[NCreeper233/endfield-baker-chat](https://github.com/NCreeper233/endfield-baker-chat)）同步更新

---

## 鸣谢
感谢原作者哔哩哔哩UP主@Nuclear_Creeper提供的支持（UI前端，角色提示词）

感谢群友 @土豆 提供的技术支持

感谢群友 @飞机大战直升机 提供的技术支持

特别感谢 BakerChat项目组 的提供的技术支持

以及感谢各位对本项目的关心与照顾

---
## 建议
我们也意识到自身测试的局限性
因此鼓励各位的积极反馈，这将会让 BakerChat-1 能更好的发展
