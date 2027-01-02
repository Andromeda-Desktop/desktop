#include "ui/builders.h"

#include "render/scene/accessible.h"
#include "render/scene/input_area.h"
#include "render/scene/input_dispatcher.h"

#include "tokens/empty.h"
#include "ui/controls/scroll_view.h"
#include "ui/palette.h"
#include "ui/style.h"

#include <algorithm>
#include <utility>

namespace ui {

  namespace {

    template <typename Props> void applyFlexProps(Flex& flex, FlexDirection direction, const Props& props) {
      flex.setDirection(direction);
      if (props.align.has_value()) {
        flex.setAlign(*props.align);
      }
      if (props.justify.has_value()) {
        flex.setJustify(*props.justify);
      }
      if (props.wrap.has_value()) {
        flex.setWrap(*props.wrap);
      }
      if (props.gap.has_value()) {
        flex.setGap(*props.gap);
      }
      if (props.padding.has_value() || props.paddingV.has_value() || props.paddingH.has_value()) {
        const float all = props.padding.value_or(0.0F);
        flex.setPadding(props.paddingV.value_or(all), props.paddingH.value_or(all));
      }
      if (props.fill.has_value()) {
        flex.setFill(*props.fill);
      }
      if (props.radius.has_value()) {
        flex.setRadius(*props.radius);
      }
      if (props.border.has_value()) {
        flex.setBorder(*props.border, props.borderWidth.value_or(1.0F));
      }
      if (props.minWidth.has_value()) {
        flex.setMinWidth(*props.minWidth);
      }
      if (props.minHeight.has_value()) {
        flex.setMinHeight(*props.minHeight);
      }
      if (props.maxWidth.has_value()) {
        flex.setMaxWidth(*props.maxWidth);
      }
      if (props.maxHeight.has_value()) {
        flex.setMaxHeight(*props.maxHeight);
      }
      if (props.widthPolicy.has_value()) {
        flex.setWidthPolicy(*props.widthPolicy);
      }
      if (props.heightPolicy.has_value()) {
        flex.setHeightPolicy(*props.heightPolicy);
      }
      if (props.fillWidth.has_value()) {
        flex.setFillWidth(*props.fillWidth);
      }
      if (props.fillHeight.has_value()) {
        flex.setFillHeight(*props.fillHeight);
      }
      if (props.clipChildren.has_value()) {
        flex.setClipChildren(*props.clipChildren);
      }
      applyNodeProps(flex, props);
    }

    template <typename Control, typename Props> void applySceneNodeProps(Control& control, const Props& props) {
      if (props.x.has_value() || props.y.has_value()) {
        control.setPosition(props.x.value_or(control.x()), props.y.value_or(control.y()));
      }
      if (props.frameWidth.has_value() || props.frameHeight.has_value()) {
        control.setFrameSize(props.frameWidth.value_or(control.width()), props.frameHeight.value_or(control.height()));
      }
      if (props.zIndex.has_value()) {
        control.setZIndex(*props.zIndex);
      }
      if (props.hitTestVisible.has_value()) {
        control.setHitTestVisible(*props.hitTestVisible);
      }
      if (props.animationManager != nullptr) {
        control.setAnimationManager(props.animationManager);
      }
    }
  } // namespace

  std::unique_ptr<Flex> flex(FlexDirection direction, const FlexProps& props) {
    auto flex = std::make_unique<Flex>();
    applyFlexProps(*flex, direction, props);
    if (props.onClick) {
      auto cover = inputArea({.onClick = [click = props.onClick](const InputArea::PointerData&) { click(); }});
      if (props.hoverFill.has_value()) {
        Flex* body = flex.get();
        cover->setOnEnter([body, hover = *props.hoverFill](const InputArea::PointerData&) { body->setFill(hover); });
        cover->setOnLeave([body, rest = props.fill.value_or(clearColorSpec())] { body->setFill(rest); });
      }
      flex->setCover(std::move(cover));
    }
    if (props.configure) {
      props.configure(*flex);
    }
    if (props.out != nullptr) {
      *props.out = flex.get();
    }
    return flex;
  }

  std::unique_ptr<Node> node(NodeProps props) {
    auto control = std::make_unique<Node>();
    if (props.clipChildren.has_value()) {
      control->setClipChildren(*props.clipChildren);
    }
    applyNodeProps(*control, props);
    applySceneNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<InputArea> inputArea(InputAreaProps props) {
    auto control = std::make_unique<InputArea>();
    if (props.acceptedButtons.has_value()) {
      control->setAcceptedButtons(*props.acceptedButtons);
    }
    if (props.cursorShape.has_value()) {
      control->setCursorShape(*props.cursorShape);
    }
    if (props.propagateEvents.has_value()) {
      control->setPropagateEvents(*props.propagateEvents);
    }
    if (props.enabled.has_value()) {
      control->setEnabled(*props.enabled);
    }
    if (props.hitShape.has_value()) {
      control->setHitShape(*props.hitShape);
    }
    if (props.focusable.has_value()) {
      control->setFocusable(*props.focusable);
    }
    if (props.tabStop.has_value()) {
      control->setTabStop(*props.tabStop);
    }
    if (props.textInputClient != nullptr) {
      control->setTextInputClient(props.textInputClient);
    }
    if (props.tooltip.has_value()) {
      control->setTooltip(std::move(*props.tooltip));
    }
    if (props.tooltipRows.has_value()) {
      control->setTooltip(std::move(*props.tooltipRows));
    }
    if (props.tooltipProvider) {
      control->setTooltipProvider(
          std::move(props.tooltipProvider), props.tooltipRefreshInterval.value_or(std::chrono::milliseconds{})
      );
    }
    if (props.tooltipPlacement.has_value()) {
      control->setTooltipPlacement(*props.tooltipPlacement);
    }
    if (props.tooltipAnchorInsets.has_value()) {
      control->setTooltipAnchorInsets(*props.tooltipAnchorInsets);
    }
    if (props.onEnter) {
      control->setOnEnter(std::move(props.onEnter));
    }
    if (props.onLeave) {
      control->setOnLeave(std::move(props.onLeave));
    }
    if (props.onMotion) {
      control->setOnMotion(std::move(props.onMotion));
    }
    if (props.onPress) {
      control->setOnPress(std::move(props.onPress));
    }
    if (props.onClick) {
      control->setOnClick(std::move(props.onClick));
    }
    if (props.onAxis) {
      control->setOnAxis(std::move(props.onAxis));
    }
    if (props.onAxisHandler) {
      control->setOnAxisHandler(std::move(props.onAxisHandler));
    }
    if (props.onKeyDown) {
      control->setOnKeyDown(std::move(props.onKeyDown));
    }
    if (props.onKeyUp) {
      control->setOnKeyUp(std::move(props.onKeyUp));
    }
    if (props.onFocusGain) {
      control->setOnFocusGain(std::move(props.onFocusGain));
    }
    if (props.onFocusLoss) {
      control->setOnFocusLoss(std::move(props.onFocusLoss));
    }
    if (props.clipChildren.has_value()) {
      control->setClipChildren(*props.clipChildren);
    }
    applyNodeProps(*control, props);
    applySceneNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Input> input(InputProps props) {
    auto control = std::make_unique<Input>();
    if (props.value.has_value()) {
      control->setValue(*props.value);
    }
    if (props.placeholder.has_value()) {
      control->setPlaceholder(*props.placeholder);
    }
    if (props.caption.has_value()) {
      control->setCaption(*props.caption);
    }
    if (props.fontSize.has_value()) {
      control->setFontSize(*props.fontSize);
    }
    if (props.controlHeight.has_value()) {
      control->setControlHeight(*props.controlHeight);
    }
    if (props.horizontalPadding.has_value()) {
      control->setHorizontalPadding(*props.horizontalPadding);
    }
    if (props.clearButtonEnabled.has_value()) {
      control->setClearButtonEnabled(*props.clearButtonEnabled);
    }
    if (props.passwordMode.has_value()) {
      control->setPasswordMode(*props.passwordMode);
    }
    if (props.invalid.has_value()) {
      control->setInvalid(*props.invalid);
    }
    if (props.frameVisible.has_value()) {
      control->setFrameVisible(*props.frameVisible);
    }
    if (props.embeddedOnSolidPrimary.has_value()) {
      control->setEmbeddedOnSolidPrimary(*props.embeddedOnSolidPrimary);
    }
    if (props.fontWeight.has_value()) {
      control->setFontWeight(*props.fontWeight);
    }
    if (props.minLayoutWidth.has_value()) {
      control->setMinLayoutWidth(*props.minLayoutWidth);
    }
    if (props.textAlign.has_value()) {
      control->setTextAlign(*props.textAlign);
    }
    if (props.onChange) {
      control->setOnChange(std::move(props.onChange));
    }
    if (props.onSubmit) {
      control->setOnSubmit(std::move(props.onSubmit));
    }
    if (props.onKeyEvent) {
      control->setOnKeyEvent(std::move(props.onKeyEvent));
    }
    if (props.onFocusLoss) {
      control->setOnFocusLoss(std::move(props.onFocusLoss));
    }
    if (props.submitOnFocusLoss.has_value()) {
      control->setSubmitOnFocusLoss(*props.submitOnFocusLoss);
    }
    if (props.enabled.has_value()) {
      control->setEnabled(*props.enabled);
    }
    if (props.surfaceOpacity.has_value()) {
      control->setSurfaceOpacity(*props.surfaceOpacity);
    }
    if (props.surfaceRole.has_value()) {
      control->setSurfaceRole(*props.surfaceRole);
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Button> button(ButtonProps props) {
    auto control = std::make_unique<Button>();
    if (props.text.has_value()) {
      control->setText(*props.text);
    }
    if (props.glyph.has_value()) {
      control->setGlyph(*props.glyph);
    }
    if (props.name.has_value()) {
      control->accessibleState().name = std::move(*props.name);
    }
    if (props.fontSize.has_value()) {
      control->setFontSize(*props.fontSize);
    }
    if (props.glyphSize.has_value()) {
      control->setGlyphSize(*props.glyphSize);
    }
    if (props.controlHeight.has_value()) {
      control->setControlHeight(*props.controlHeight);
    }
    if (props.enabled.has_value()) {
      control->setEnabled(*props.enabled);
    }
    if (props.selected.has_value()) {
      control->setSelected(*props.selected);
    }
    if (props.contentAlign.has_value()) {
      control->setContentAlign(*props.contentAlign);
    }
    if (props.variant.has_value()) {
      control->setVariant(*props.variant);
    }
    if (props.customPalette.has_value()) {
      control->setCustomPalette(*props.customPalette);
    }
    if (props.surfaceOpacity.has_value()) {
      control->setSurfaceOpacity(*props.surfaceOpacity);
    }
    if (props.onClick) {
      control->setOnClick(std::move(props.onClick));
    }
    if (props.onRightClick) {
      control->setOnRightClick(std::move(props.onRightClick));
    }
    if (props.onPress) {
      control->setOnPress(std::move(props.onPress));
    }
    if (props.onMotion) {
      control->setOnMotion(std::move(props.onMotion));
    }
    if (props.onPointerMotion) {
      control->setOnPointerMotion(std::move(props.onPointerMotion));
    }
    if (props.onEnter) {
      control->setOnEnter(std::move(props.onEnter));
    }
    if (props.onLeave) {
      control->setOnLeave(std::move(props.onLeave));
    }
    if (props.badge.has_value()) {
      control->setBadge(*props.badge);
    }
    if (props.badgeFontSize.has_value()) {
      control->setBadgeFontSize(*props.badgeFontSize);
    }
    if (props.tooltip.has_value()) {
      control->setTooltip(*props.tooltip);
    }
    if (props.minWidth.has_value()) {
      control->setMinWidth(*props.minWidth);
    }
    if (props.minHeight.has_value()) {
      control->setMinHeight(*props.minHeight);
    } else if (props.height.has_value() && !props.controlHeight.has_value()) {
      // A height under the button's own minimum wins, or the button hangs out of a low row.
      control->setMinHeight(std::min(*props.height, Style::scaledDefault(Style::controlHeight)));
    }
    if (props.maxWidth.has_value()) {
      control->setMaxWidth(*props.maxWidth);
    }
    if (props.maxHeight.has_value()) {
      control->setMaxHeight(*props.maxHeight);
    }
    if (props.padding.has_value()
        || props.paddingV.has_value()
        || props.paddingH.has_value()
        || props.paddingTop.has_value()
        || props.paddingRight.has_value()
        || props.paddingBottom.has_value()
        || props.paddingLeft.has_value()) {
      const float allPadding = props.padding.value_or(0.0F);
      const float verticalPadding = props.paddingV.value_or(allPadding);
      const float horizontalPadding = props.paddingH.value_or(allPadding);
      control->setPadding(
          props.paddingTop.value_or(verticalPadding), props.paddingRight.value_or(horizontalPadding),
          props.paddingBottom.value_or(verticalPadding), props.paddingLeft.value_or(horizontalPadding)
      );
    }
    if (props.gap.has_value()) {
      control->setGap(*props.gap);
    }
    if (props.radius.has_value()) {
      control->setRadius(*props.radius);
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Label> label(LabelProps props) {
    auto control = std::make_unique<Label>();
    if (props.text.has_value()) {
      control->setText(*props.text);
    }
    if (props.fontSize.has_value()) {
      control->setFontSize(*props.fontSize);
    }
    if (props.fontFamily.has_value()) {
      control->setFontFamily(std::move(*props.fontFamily));
    }
    if (props.fontFeatures.has_value()) {
      control->setFontFeatures(std::move(*props.fontFeatures));
    }
    if (props.color.has_value()) {
      control->setColor(*props.color);
    }
    if (props.minWidth.has_value()) {
      control->setMinWidth(*props.minWidth);
    }
    if (props.maxWidth.has_value()) {
      control->setMaxWidth(*props.maxWidth);
    }
    if (props.maxLines.has_value()) {
      control->setMaxLines(*props.maxLines);
    }
    if (props.fontWeight.has_value()) {
      control->setFontWeight(*props.fontWeight);
    }
    if (props.textAlign.has_value()) {
      control->setTextAlign(*props.textAlign);
    }
    if (props.ellipsize.has_value()) {
      control->setEllipsize(*props.ellipsize);
    }
    if (props.baselineMode.has_value()) {
      control->setBaselineMode(*props.baselineMode);
    }
    if (props.autoScroll.has_value()) {
      control->setAutoScroll(*props.autoScroll);
    }
    if (props.autoScrollSpeed.has_value()) {
      control->setAutoScrollSpeed(*props.autoScrollSpeed);
    }
    if (props.autoScrollOnlyWhenHovered.has_value()) {
      control->setAutoScrollOnlyWhenHovered(*props.autoScrollOnlyWhenHovered);
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Box> box(BoxProps props) {
    auto control = std::make_unique<Box>();
    if (props.cardStyleScale.has_value()) {
      control->setCardStyle(*props.cardStyleScale, props.cardStyleFillOpacity.value_or(1.0F));
    }
    if (props.fill.has_value()) {
      control->setFill(*props.fill);
    }
    if (props.border.has_value()) {
      control->setBorder(*props.border, props.borderWidth.value_or(1.0F));
    }
    if (props.radius.has_value()) {
      control->setRadius(*props.radius);
    }
    if (props.softness.has_value()) {
      control->setSoftness(*props.softness);
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Glyph> glyph(GlyphProps props) {
    auto control = std::make_unique<Glyph>();
    if (props.glyph.has_value()) {
      (void)control->setGlyph(*props.glyph);
    }
    if (props.codepoint.has_value()) {
      (void)control->setCodepoint(*props.codepoint);
    }
    if (props.glyphSize.has_value()) {
      control->setGlyphSize(*props.glyphSize);
    }
    if (props.color.has_value()) {
      control->setColor(*props.color);
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Image> image(ImageProps props) {
    auto control = std::make_unique<Image>();
    if (props.fit.has_value()) {
      control->setFit(*props.fit);
    }
    if (props.radius.has_value()) {
      control->setRadius(*props.radius);
    }
    if (props.padding.has_value()) {
      control->setPadding(*props.padding);
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Separator> separator(SeparatorProps props) {
    auto control = std::make_unique<Separator>();
    if (props.color.has_value()) {
      control->setColor(*props.color);
    }
    if (props.thickness.has_value()) {
      control->setThickness(*props.thickness);
    }
    if (props.spacing.has_value()) {
      control->setSpacing(*props.spacing);
    }
    if (props.orientation.has_value()) {
      control->setOrientation(*props.orientation);
    }
    if (props.gradientEdges.has_value()) {
      control->setGradientEdges(*props.gradientEdges);
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Select> select(SelectProps props) {
    auto control = std::make_unique<Select>();
    if (props.options.has_value()) {
      control->setOptions(std::move(*props.options));
    }
    if (props.selectedIndex.has_value()) {
      control->setSelectedIndex(*props.selectedIndex);
    }
    if (props.clearSelection.value_or(false)) {
      control->clearSelection();
    }
    if (props.placeholder.has_value()) {
      control->setPlaceholder(*props.placeholder);
    }
    if (props.fontSize.has_value()) {
      control->setFontSize(*props.fontSize);
    }
    if (props.controlHeight.has_value()) {
      control->setControlHeight(*props.controlHeight);
    }
    if (props.horizontalPadding.has_value()) {
      control->setHorizontalPadding(*props.horizontalPadding);
    }
    if (props.glyphSize.has_value()) {
      control->setGlyphSize(*props.glyphSize);
    }
    if (props.optionIndicators.has_value()) {
      control->setOptionIndicators(std::move(*props.optionIndicators));
    }
    if (props.colorSwatchPreviews.has_value()) {
      control->setColorSwatchPreviews(std::move(*props.colorSwatchPreviews));
    }
    if (props.notifyOnReselect.has_value()) {
      control->setNotifyOnReselect(*props.notifyOnReselect);
    }
    if (props.enabled.has_value()) {
      control->setEnabled(*props.enabled);
    }
    if (props.surfaceOpacity.has_value()) {
      control->setSurfaceOpacity(*props.surfaceOpacity);
    }
    if (props.onSelectionChanged) {
      control->setOnSelectionChanged(std::move(props.onSelectionChanged));
    }
    if (props.optionSubtitles.has_value()) {
      control->setOptionSubtitles(std::move(*props.optionSubtitles));
    }
    if (props.separatorBefore.has_value()) {
      control->setSeparatorBefore(*props.separatorBefore);
    }
    if (!props.actions.empty()) {
      control->setActions(std::move(props.actions), std::move(props.onAction));
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Slider> slider(SliderProps props) {
    auto control = std::make_unique<Slider>();
    // Before the range and the value: both snap to the step they find.
    if (props.stepRatio.has_value()) {
      control->setStepRatio(*props.stepRatio);
    }
    if (props.minValue.has_value() || props.maxValue.has_value()) {
      control->setRange(props.minValue.value_or(control->minValue()), props.maxValue.value_or(control->maxValue()));
    }
    if (props.step.has_value()) {
      control->setStep(*props.step);
    }
    if (props.value.has_value()) {
      control->setValue(*props.value);
    }
    if (props.enabled.has_value()) {
      control->setEnabled(*props.enabled);
    }
    if (props.trackHeight.has_value()) {
      control->setTrackHeight(*props.trackHeight);
    }
    if (props.thumbSize.has_value()) {
      control->setThumbSize(*props.thumbSize);
    }
    if (props.controlHeight.has_value()) {
      control->setControlHeight(*props.controlHeight);
    }
    if (props.wheelAdjustEnabled.has_value()) {
      control->setWheelAdjustEnabled(*props.wheelAdjustEnabled);
    }
    if (props.onValueChanged) {
      control->setOnValueChanged(std::move(props.onValueChanged));
    }
    if (props.onDragEnd) {
      control->setOnDragEnd(std::move(props.onDragEnd));
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<RangeSlider> rangeSlider(RangeSliderProps props) {
    auto control = std::make_unique<RangeSlider>();
    if (props.minValue.has_value() || props.maxValue.has_value()) {
      control->setRange(props.minValue.value_or(control->minValue()), props.maxValue.value_or(control->maxValue()));
    }
    if (props.step.has_value()) {
      control->setStep(*props.step);
    }
    if (props.lowValue.has_value() || props.highValue.has_value()) {
      control->setValues(props.lowValue.value_or(control->lowValue()), props.highValue.value_or(control->highValue()));
    }
    if (props.enabled.has_value()) {
      control->setEnabled(*props.enabled);
    }
    if (props.trackHeight.has_value()) {
      control->setTrackHeight(*props.trackHeight);
    }
    if (props.thumbSize.has_value()) {
      control->setThumbSize(*props.thumbSize);
    }
    if (props.controlHeight.has_value()) {
      control->setControlHeight(*props.controlHeight);
    }
    if (props.onLowChanged) {
      control->setOnLowChanged(std::move(props.onLowChanged));
    }
    if (props.onHighChanged) {
      control->setOnHighChanged(std::move(props.onHighChanged));
    }
    if (props.onDragEnd) {
      control->setOnDragEnd(std::move(props.onDragEnd));
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Segmented> segmented(SegmentedProps props) {
    auto control = std::make_unique<Segmented>();
    if (props.text.has_value()) {
      control->setText(*props.text);
    }
    if (props.scale.has_value()) {
      control->setScale(*props.scale);
    }
    if (props.compact.has_value()) {
      control->setCompact(*props.compact);
    }
    if (props.enabled.has_value()) {
      control->setEnabled(*props.enabled);
    }
    if (props.surfaceOpacity.has_value()) {
      control->setSurfaceOpacity(*props.surfaceOpacity);
    }
    if (props.surfaceRole.has_value()) {
      control->setSurfaceRole(*props.surfaceRole);
    }
    if (props.equalSegmentWidths.has_value()) {
      control->setEqualSegmentWidths(*props.equalSegmentWidths);
    }
    if (props.options.has_value()) {
      std::size_t index = 0;
      for (const auto& option : *props.options) {
        control->addOption(option.label, option.glyph);
        if (!option.tooltip.empty()) {
          control->setOptionTooltip(index, option.tooltip);
        }
        ++index;
      }
    }
    if (props.selectedIndex.has_value()) {
      control->setSelectedIndex(*props.selectedIndex);
    }
    if (props.onChange) {
      control->setOnChange(std::move(props.onChange));
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<ScrollView> scrollView(ScrollViewProps props) {
    auto control = std::make_unique<ScrollView>();
    if (props.orientation.has_value()) {
      control->setOrientation(*props.orientation);
    }
    if (props.contentScale.has_value()) {
      control->setContentScale(*props.contentScale);
    }
    if (props.state != nullptr) {
      control->bindState(props.state);
    }
    if (props.scrollbarVisible.has_value()) {
      control->setScrollbarVisible(*props.scrollbarVisible);
    }
    if (props.maxContentWidth.has_value()) {
      control->setMaxContentWidth(*props.maxContentWidth, props.contentAlign);
    }
    if (props.viewportPaddingH.has_value()) {
      control->setViewportPaddingH(*props.viewportPaddingH);
    }
    if (props.viewportPaddingV.has_value()) {
      control->setViewportPaddingV(*props.viewportPaddingV);
    }
    if (props.fill.has_value()) {
      control->setFill(*props.fill);
    }
    if (props.radius.has_value()) {
      control->setRadius(*props.radius);
    }
    if (props.softness.has_value()) {
      control->setSoftness(*props.softness);
    }
    if (props.minWidth.has_value()) {
      control->setMinWidth(*props.minWidth);
    }
    if (props.minHeight.has_value()) {
      control->setMinHeight(*props.minHeight);
    }
    if (props.fillWidth.has_value()) {
      control->setFillWidth(*props.fillWidth);
    }
    if (props.fillHeight.has_value()) {
      control->setFillHeight(*props.fillHeight);
    }
    if (props.onScrollChanged) {
      control->setOnScrollChanged(std::move(props.onScrollChanged));
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<VirtualGridView> virtualGridView(VirtualGridViewProps props) {
    auto control = std::make_unique<VirtualGridView>();
    if (props.contentScale.has_value()) {
      control->setScale(*props.contentScale);
    }
    if (props.columns.has_value()) {
      control->setColumns(*props.columns);
    }
    if (props.minCellWidth.has_value()) {
      control->setMinCellWidth(*props.minCellWidth);
    }
    if (props.cellHeight.has_value()) {
      control->setCellHeight(*props.cellHeight);
    }
    if (props.squareCells.has_value()) {
      control->setSquareCells(*props.squareCells);
    }
    if (props.columnGap.has_value()) {
      control->setColumnGap(*props.columnGap);
    }
    if (props.rowGap.has_value()) {
      control->setRowGap(*props.rowGap);
    }
    if (props.overscanRows.has_value()) {
      control->setOverscanRows(*props.overscanRows);
    }
    if (props.strip.has_value()) {
      control->setStrip(*props.strip);
    }
    if (props.itemCursorShape.has_value()) {
      control->setItemCursorShape(*props.itemCursorShape);
    }
    if (props.scrollbarVisible.has_value()) {
      control->scrollView().setScrollbarVisible(*props.scrollbarVisible);
    }
    if (props.scrollCardStyleScale.has_value()) {
      control->scrollView().setCardStyle(*props.scrollCardStyleScale);
    }
    if (props.state != nullptr) {
      control->bindScrollState(props.state);
    }
    if (props.adapter != nullptr) {
      control->setAdapter(props.adapter);
    }
    applyNodeProps(*control, props);
    if (props.onSelectionChanged) {
      control->setOnSelectionChanged(std::move(props.onSelectionChanged));
    }
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<VirtualListView> virtualListView(VirtualListViewProps props) {
    auto control = std::make_unique<VirtualListView>();
    if (props.contentScale.has_value()) {
      control->setContentScale(*props.contentScale);
    }
    if (props.itemGap.has_value()) {
      control->setItemGap(*props.itemGap);
    }
    if (props.overscanItems.has_value()) {
      control->setOverscanItems(*props.overscanItems);
    }
    if (props.state != nullptr) {
      control->bindScrollState(props.state);
    }
    if (props.adapter != nullptr) {
      control->setAdapter(props.adapter);
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<SearchPicker> searchPicker(SearchPickerProps props) {
    auto control = std::make_unique<SearchPicker>();
    if (props.placeholder.has_value()) {
      control->setPlaceholder(*props.placeholder);
    }
    if (props.emptyText.has_value()) {
      control->setEmptyText(*props.emptyText);
    }
    if (props.selectedValue.has_value()) {
      control->setSelectedValue(*props.selectedValue);
    }
    if (props.options.has_value()) {
      control->setOptions(std::move(*props.options));
    }
    if (props.onActivated) {
      control->setOnActivated(std::move(props.onActivated));
    }
    if (props.onCancel) {
      control->setOnCancel(std::move(props.onCancel));
    }
    if (props.enabled.has_value()) {
      control->setEnabled(*props.enabled);
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Toggle> toggle(ToggleProps props) {
    auto control = std::make_unique<Toggle>();
    if (props.scale.has_value()) {
      control->setScale(*props.scale);
    }
    if (props.toggleSize.has_value()) {
      control->setToggleSize(*props.toggleSize);
    }
    if (props.checkedImmediate.has_value()) {
      control->setCheckedImmediate(*props.checkedImmediate);
    } else if (props.checked.has_value()) {
      control->setChecked(*props.checked);
    }
    if (props.enabled.has_value()) {
      control->setEnabled(*props.enabled);
    }
    if (props.onChange) {
      control->setOnChange(std::move(props.onChange));
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Checkbox> checkbox(CheckboxProps props) {
    auto control = std::make_unique<Checkbox>();
    if (props.checked.has_value()) {
      control->setChecked(*props.checked);
    }
    if (props.enabled.has_value()) {
      control->setEnabled(*props.enabled);
    }
    if (props.scale.has_value()) {
      control->setScale(*props.scale);
    }
    if (props.checkedFill.has_value() || props.checkedBorder.has_value() || props.checkedGlyph.has_value()) {
      control->setCheckedColors(props.checkedFill, props.checkedBorder, props.checkedGlyph);
    }
    if (props.onChange) {
      control->setOnChange(std::move(props.onChange));
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<RadioButton> radioButton(RadioButtonProps props) {
    auto control = std::make_unique<RadioButton>();
    if (props.scale.has_value()) {
      control->setScale(*props.scale);
    }
    if (props.checked.has_value()) {
      control->setChecked(*props.checked);
    }
    if (props.enabled.has_value()) {
      control->setEnabled(*props.enabled);
    }
    if (props.onChange) {
      control->setOnChange(std::move(props.onChange));
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Stepper> stepper(StepperProps props) {
    auto control = std::make_unique<Stepper>();
    if (props.scale.has_value()) {
      control->setScale(*props.scale);
    }
    if (props.minValue.has_value() || props.maxValue.has_value()) {
      control->setRange(props.minValue.value_or(control->minValue()), props.maxValue.value_or(control->maxValue()));
    }
    if (props.step.has_value()) {
      control->setStep(*props.step);
    }
    if (props.valueSuffix.has_value()) {
      control->setValueSuffix(std::move(*props.valueSuffix));
    }
    if (props.value.has_value()) {
      control->setValue(*props.value);
    }
    if (props.enabled.has_value()) {
      control->setEnabled(*props.enabled);
    }
    if (props.surfaceOpacity.has_value()) {
      control->setSurfaceOpacity(*props.surfaceOpacity);
    }
    if (props.onValueChanged) {
      control->setOnValueChanged(std::move(props.onValueChanged));
    }
    if (props.onValueCommitted) {
      control->setOnValueCommitted(std::move(props.onValueCommitted));
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Spinner> spinner(SpinnerProps props) {
    auto control = std::make_unique<Spinner>();
    if (props.color.has_value()) {
      control->setColor(*props.color);
    }
    if (props.spinnerSize.has_value()) {
      control->setSpinnerSize(*props.spinnerSize);
    }
    if (props.thickness.has_value()) {
      control->setThickness(*props.thickness);
    }
    if (props.spinning.has_value()) {
      if (*props.spinning) {
        control->start();
      } else {
        control->stop();
      }
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<ProgressBar> progressBar(ProgressBarProps props) {
    auto control = std::make_unique<ProgressBar>();
    if (props.fill.has_value()) {
      control->setFill(*props.fill);
    }
    if (props.track.has_value()) {
      control->setTrack(*props.track);
    }
    if (props.radius.has_value()) {
      control->setRadius(*props.radius);
    }
    if (props.softness.has_value()) {
      control->setSoftness(*props.softness);
    }
    if (props.orientation.has_value()) {
      control->setOrientation(*props.orientation);
    }
    if (props.progress.has_value()) {
      control->setProgress(*props.progress);
    }
    applyNodeProps(*control, props);
    if (props.configure) {
      props.configure(*control);
    }
    if (props.out != nullptr) {
      *props.out = control.get();
    }
    return control;
  }

  std::unique_ptr<Spacer> spacer() { return std::make_unique<Spacer>(); }

  std::unique_ptr<Flex> keycap(const KeycapProps& props) {
    const float s = props.scale;
    const float h = Tokens::sizeKeycap * s;
    auto cap = row({.align = FlexAlign::Center, .paddingH = Tokens::spaceP4 * s, .radius = Style::scaledRadius(Tokens::radiusR4, s),
                    .border = colorSpecFromRole(ColorRole::Separator), .borderWidth = Style::borderWidth,
                    .minHeight = h, .maxHeight = h});
    cap->addChild(label({.text = props.text, .fontSize = Tokens::typeCaption.size * s, .fontWeight = FontWeight::Medium,
                         .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 1}));
    return cap;
  }

  namespace {

    // Height follows the renderer's text scale: control_m, control_l at XL text, unless the caller fixes it.
    class SearchCapsule final : public Flex {
    public:
      // endSize: logical height of the trailing keycap or buttons; 0 when none.
      SearchCapsule(std::optional<float> height, float scale, float endSize, std::optional<float> radius)
          : m_height(height), m_scale(scale), m_endSize(endSize), m_radius(radius) {}

      void setInput(Input* input) noexcept { m_input = input; }
      // The last trailing node: the end inset follows it while it shows.
      void setEnd(const Node* end) noexcept { m_end = end; }

      // Rulebook 11: the ring shows while the field has focus and the last input was the keyboard's.
      void showFocusRing() {
        auto ring = std::make_unique<Flex>();
        ring->setParticipatesInLayout(false);
        ring->setBorder(focusRingColorSpec(), Style::focusRingWidth);
        ring->setVisible(false);
        m_ring = static_cast<Flex*>(addChild(std::move(ring)));
        m_input->setOnFocusGain([this] { syncRing(); });
        m_input->setOnFocusLoss([this] { syncRing(); });
        m_input->inputArea()->setOnFocusVisibleChange([this] { syncRing(); });
      }

    protected:
      void doLayout(Renderer& renderer) override {
        fit(renderer.textScale());
        Flex::doLayout(renderer);
        placeRing();
      }
      void doArrange(Renderer& renderer, const LayoutRect& rect) override {
        Flex::doArrange(renderer, rect);
        placeRing();
      }
      LayoutSize doMeasure(Renderer& renderer, const LayoutConstraints& constraints) override {
        fit(renderer.textScale());
        return Flex::doMeasure(renderer, constraints);
      }

    private:
      void syncRing() {
        const bool on = m_input->inputArea()->focused() && InputDispatcher::focusVisible();
        if (m_ring->visible() == on) {
          return;
        }
        m_ring->setVisible(on);
        markLayoutDirty();
      }

      // Concentric outward: the gap, then the ring.
      void placeRing() {
        if (m_ring == nullptr || !m_ring->visible()) {
          return;
        }
        const float out = Style::focusRingGap + Style::focusRingWidth;
        m_ring->setPosition(-out, -out);
        m_ring->setSize(out + width() + out, out + height() + out);
        m_ring->setRadius(radius() + out);
      }

      void fit(float textScale) {
        const float base = m_height.value_or(textScale >= Tokens::typeRulesTextScaleXl ? Tokens::sizeControlL
                                                                                         : Tokens::sizeControlM);
        const float h = base * m_scale;
        const float endSize = m_end != nullptr && m_end->visible() ? m_endSize : 0.0F;
        if (std::pair{h, endSize} == m_applied) {
          return;
        }
        m_applied = {h, endSize};
        setMinHeight(h);
        setMaxHeight(h);
        setRadius(m_radius ? Style::scaledRadius(*m_radius, m_scale) : h / 2.0F);
        const float endInset = (h - endSize * m_scale) / 2.0F; // R5: concentric with the end cap
        setPadding(0.0F, endSize > 0.0F ? endInset : Tokens::spaceP8 * m_scale, 0.0F,
                   (h - Tokens::sizeSymbol * m_scale) / 2.0F);
        if (m_input != nullptr) {
          m_input->setControlHeight(h);
        }
      }

      std::optional<float> m_height;
      float m_scale;
      float m_endSize;
      std::optional<float> m_radius; // logical; none: a capsule
      Input* m_input = nullptr;
      Flex* m_ring = nullptr;
      const Node* m_end = nullptr;
      std::pair<float, float> m_applied{}; // height px, logical end size
    };

  } // namespace

  std::unique_ptr<Flex> emptyState(EmptyStateProps props) {
    const float s = props.scale;
    auto column = ui::column({.align = FlexAlign::Center, .gap = 0.0F, .maxWidth = Tokens::componentEmptyMaxWidth * s});
    const auto space = [&column, s](float height) { column->addChild(node({.height = height * s})); };
    column->addChild(props.picture ? std::move(props.picture)
                                   : glyph({.glyph = std::move(props.glyph), .glyphSize = Tokens::componentEmptySymbol * s,
                                            .color = colorSpecFromRole(ColorRole::Label3)}));
    space(Tokens::spaceP16);
    auto title = label({.text = std::move(props.title), .fontSize = Tokens::typeTitle3.size * s,
                        .fontWeight = FontWeight::SemiBold, .color = colorSpecFromRole(ColorRole::Label1), .maxLines = 2,
                        .textAlign = TextAlign::Center, .ellipsize = props.titleEllipsize});
    title->setLineHeight(Tokens::typeTitle3.line * s);
    column->addChild(std::move(title));
    if (!props.body.empty()) {
      space(Tokens::spaceP4);
      auto body = label({.text = std::move(props.body), .fontSize = Tokens::typeParagraph.size * s,
                         .color = colorSpecFromRole(ColorRole::Label2), .maxLines = 2, .textAlign = TextAlign::Center,
                         .ellipsize = TextEllipsize::End});
      body->setLineHeight(Tokens::typeParagraph.line * s);
      column->addChild(std::move(body));
    }
    if (props.action) {
      space(Tokens::spaceP16);
      column->addChild(std::move(props.action));
    }
    auto box = ui::column({.align = FlexAlign::Center, .justify = FlexJustify::Center, .gap = 0.0F, .flexGrow = 1.0F});
    box->addChild(std::move(column));
    return box;
  }

  std::unique_ptr<Flex> searchCapsule(SearchCapsuleProps props) {
    const float s = props.scale;
    const float h = props.height.value_or(Tokens::sizeControlM) * s;
    const float endSize = !props.keycap.empty() ? Tokens::sizeKeycap : props.trailing.empty() ? 0.0F : Tokens::sizeControlS;
    auto capsule = std::make_unique<SearchCapsule>(props.height, s, endSize, props.radius);
    capsule->setDirection(FlexDirection::Horizontal);
    capsule->setAlign(FlexAlign::Center);
    capsule->setGap(Tokens::spaceP8 * s);
    capsule->setFill(colorSpecFromRole(ColorRole::Fill2));
    if (props.flexGrow) {
      capsule->setFlexGrow(*props.flexGrow);
    }
    capsule->addChild(glyph({.glyph = std::string("search"), .glyphSize = Tokens::sizeSymbol * s,
                             .color = colorSpecFromRole(ColorRole::Label2)}));
    Input* field = nullptr;
    capsule->addChild(input({.out = &field, .value = std::move(props.value), .placeholder = std::move(props.placeholder),
                             .fontSize = Tokens::typeBody.size * s, .controlHeight = h, .horizontalPadding = 0.0F,
                             .clearButtonEnabled = props.clearButton, .frameVisible = false, .flexGrow = 1.0F,
                             .onChange = std::move(props.onChange),
                             .onSubmit = std::move(props.onSubmit), .onKeyEvent = std::move(props.onKeyEvent)}));
    capsule->setInput(field);
    if (props.out != nullptr) {
      *props.out = field;
    }
    if (!props.keycap.empty()) {
      capsule->setEnd(capsule->addChild(keycap({.text = props.keycap, .scale = s})));
    }
    for (auto& node : props.trailing) {
      capsule->setEnd(capsule->addChild(std::move(node)));
    }
    if (props.focusRing) {
      capsule->showFocusRing();
    }
    return capsule;
  }

} // namespace ui
