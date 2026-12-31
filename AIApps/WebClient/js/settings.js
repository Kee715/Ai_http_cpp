import {api, authVersion} from './api.js';
import {$} from './ui.js';

let modelSequence = 0;
let customSequence = 0;
let modelsSequence = 0;
let modelQueryTimer;
let hasSavedKey = false;
let settingsBusy = false;
let modelLoading = false;

export function resetSettings() {
  ++modelSequence;
  ++customSequence;
  ++modelsSequence;
  clearTimeout(modelQueryTimer);
  setSavedKey(false);
  modelLoading = false;
  renderModel('');
  $('settingsDialog').close();
  $('customUrl').value = '';
  $('customName').value = '';
  $('customKey').value = '';
  $('modelOptions').replaceChildren();
  settingsBusy = false;
  $('settingsFields').disabled = false;
}

function settingsNotice(message) {
  $('settingsNotice').textContent = message;
  $('settingsNotice').hidden = !message;
}

function renderModel(model) {
  const label = model || '模拟模式';
  $('modelBadge').textContent = label;
  $('modelBadge').title = label;
}

export async function loadModelSettings() {
  if (settingsBusy || modelLoading) return;
  modelLoading = true;
  const version = authVersion;
  const sequence = modelSequence;
  try {
    const settings = await api('/model/settings');
    if (version !== authVersion || sequence !== modelSequence) return;
    renderModel(settings.model);
  } catch (error) {
    if (version === authVersion && sequence === modelSequence) $('modelBadge').title = error.message;
  } finally {
    if (version === authVersion) modelLoading = false;
  }
}

async function loadCustomModel() {
  const version = authVersion;
  const sequence = ++customSequence;
  clearTimeout(modelQueryTimer);
  ++modelsSequence;
  const controls = ['protocol', 'customUrl', 'customName', 'customKey', 'saveCustom', 'clearCustom', 'fetchModels'];
  controls.forEach(id => { $(id).disabled = true; });
  try {
    const config = await api('/model/custom');
    if (version !== authVersion || sequence !== customSequence) return;
    $('customUrl').value = config.baseUrl || '';
    $('customName').value = config.model || '';
    $('customKey').value = '';
    $('protocol').value = config.protocol || 'openai_chat_completions';
    setSavedKey(config.hasKey);
    $('modelOptions').replaceChildren();
    $('customStatus').textContent = config.configured ? '已保存 API 连接' : '尚未配置 API，当前使用模拟模式';
  } catch (error) {
    if (version === authVersion && sequence === customSequence) $('customStatus').textContent = '读取失败：' + error.message;
  } finally {
    if (version === authVersion && sequence === customSequence) {
      controls.forEach(id => { $(id).disabled = false; });
      if ($('settingsDialog').open) modelQueryTimer = setTimeout(() => fetchModels(false), 900);
    }
  }
}

function setSavedKey(saved) {
  hasSavedKey = saved;
  $('customKey').placeholder = saved ? '已保存，同一地址和协议可留空' : '请输入 API Key';
}

async function updateSettings(operation) {
  if (settingsBusy) return;
  const version = authVersion;
  settingsBusy = true;
  clearTimeout(modelQueryTimer);
  ++modelsSequence;
  $('settingsFields').disabled = true;
  settingsNotice('');
  try { await operation(version); }
  catch (error) { if (version === authVersion) settingsNotice(error.message); }
  finally {
    if (version === authVersion) {
      settingsBusy = false;
      $('settingsFields').disabled = false;
      $('fetchModels').disabled = false;
    }
  }
}

$('openSettings').onclick = () => {
  settingsNotice('');
  $('settingsDialog').showModal();
  if (!settingsBusy) { loadModelSettings(); loadCustomModel(); }
};
$('closeSettings').onclick = () => $('settingsDialog').close();
$('settingsDialog').addEventListener('close', () => {
  $('customKey').value = '';
  clearTimeout(modelQueryTimer);
  ++modelsSequence;
  $('fetchModels').disabled = false;
});
$('settingsDialog').addEventListener('click', event => {
  const rect = $('settingsDialog').getBoundingClientRect();
  if (event.target === $('settingsDialog') && (event.clientX < rect.left || event.clientX > rect.right || event.clientY < rect.top || event.clientY > rect.bottom)) $('settingsDialog').close();
});
$('refreshModel').onclick = () => { loadModelSettings(); loadCustomModel(); };
$('saveCustom').onclick = () => updateSettings(async version => {
  const model = $('customName').value.trim();
  if (!model) throw new Error('请选择模型或输入模型 ID。');
  const config = await api('/model/custom', {protocol: $('protocol').value, baseUrl: $('customUrl').value.trim(), model, apiKey: $('customKey').value});
  if (version !== authVersion) return;
  $('customKey').value = '';
  setSavedKey(true);
  ++modelSequence;
  renderModel(config.model);
  $('customStatus').textContent = '已保存 API 连接';
  settingsNotice('自定义 API 已保存并启用');
});
$('clearCustom').onclick = () => updateSettings(async version => {
  await api('/model/custom/clear', {});
  if (version !== authVersion) return;
  $('customUrl').value = ''; $('customName').value = ''; $('customKey').value = '';
  $('modelOptions').replaceChildren();
  setSavedKey(false);
  ++modelSequence;
  renderModel('');
  $('customStatus').textContent = '尚未配置 API，当前使用模拟模式';
  settingsNotice('API 连接已删除，已切换到模拟模式');
});

async function fetchModels(explicitRequest = true) {
  if (!$('settingsDialog').open || settingsBusy || $('customUrl').disabled) return;
  if (!$('customUrl').value.trim().startsWith('https://') || (!$('customKey').value && !hasSavedKey)) {
    if (explicitRequest) $('customStatus').textContent = '请先填写 HTTPS Base URL 和 API Key。';
    return;
  }
  clearTimeout(modelQueryTimer);
  const version = authVersion;
  const sequence = ++modelsSequence;
  $('fetchModels').disabled = true;
  $('customStatus').textContent = '正在获取模型列表…';
  try {
    const result = await api('/model/models', {protocol: $('protocol').value, baseUrl: $('customUrl').value.trim(), apiKey: $('customKey').value});
    if (version !== authVersion || sequence !== modelsSequence) return;
    $('modelOptions').replaceChildren();
    for (const model of result.models) {
      const option = document.createElement('option');
      option.value = model.id;
      option.label = model.name;
      $('modelOptions').append(option);
    }
    if (!$('customName').value && result.models.length) $('customName').value = result.models[0].id;
    $('customStatus').textContent = result.models.length ? `已获取 ${result.models.length} 个模型，请选择支持对话的模型。` : '服务未返回模型，可手动填写模型 ID。';
  } catch (error) {
    if (version === authVersion && sequence === modelsSequence) $('customStatus').textContent = error.message;
  } finally {
    if (version === authVersion && sequence === modelsSequence) $('fetchModels').disabled = false;
  }
}
$('fetchModels').onclick = () => fetchModels();
for (const id of ['protocol', 'customUrl', 'customKey']) {
  $(id).addEventListener('input', () => {
    ++modelsSequence;
    clearTimeout(modelQueryTimer);
    $('modelOptions').replaceChildren();
    $('fetchModels').disabled = false;
    $('customStatus').textContent = '连接信息已修改，正在等待获取模型列表…';
    modelQueryTimer = setTimeout(() => fetchModels(false), 900);
  });
}
