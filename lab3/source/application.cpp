#include "application.hpp"

#include <imgui.h>
#include <vulkan/vulkan.h>
#include <vk_mem_alloc.h>
#define STB_IMAGE_IMPLEMENTATION
#include <stb_image.h>

#include <array>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <cstring>
#include <fstream>
#include <iostream>
#include <vector>

namespace application {
namespace {
constexpr uint32_t SEGMENTS = 64;
constexpr const char* TEXTURE_PATH = "assets/cone_texture.png";

VkShaderModule vertex_shader = VK_NULL_HANDLE, fragment_shader = VK_NULL_HANDLE;
VkPipelineLayout pipeline_layout = VK_NULL_HANDLE;
VkPipeline graphics_pipeline = VK_NULL_HANDLE;
VkDescriptorSetLayout descriptor_set_layout = VK_NULL_HANDLE;
VkDescriptorPool descriptor_pool = VK_NULL_HANDLE;
VkDescriptorSet descriptor_set = VK_NULL_HANDLE;

VkBuffer vertex_buffer = VK_NULL_HANDLE, index_buffer = VK_NULL_HANDLE;
VmaAllocation vertex_allocation = VK_NULL_HANDLE, index_allocation = VK_NULL_HANDLE;
VkBuffer uniform_buffer = VK_NULL_HANDLE;
VmaAllocation uniform_allocation = VK_NULL_HANDLE;
void* uniform_mapped = nullptr;
VkDeviceSize uniform_stride = 0;

VkImage texture_image = VK_NULL_HANDLE;
VmaAllocation texture_allocation = VK_NULL_HANDLE;
VkImageView texture_view = VK_NULL_HANDLE;
VkSampler texture_sampler = VK_NULL_HANDLE;

float rotation_y = 0.55f;
float camera_x = 0.0f, camera_y = 0.0f, camera_z = 3.0f;
float camera_yaw = 0.0f, camera_pitch = 0.0f, fov = 1.0f;
float light_x = -0.5f, light_y = -1.0f, light_z = -0.7f;
float light_r = 1.0f, light_g = 1.0f, light_b = 1.0f;
float light_intensity = 0.9f, ambient = 0.22f;
float spec_r = 1.0f, spec_g = 1.0f, spec_b = 1.0f, shininess = 32.0f;

struct Vertex { float position[3]; float normal[3]; float uv[2]; };
struct alignas(16) SceneUniform {
    float camera[4];       // xyz, yaw
    float camera_projection[4]; // pitch, fov, aspect, unused
    float light_direction[4];   // xyz, intensity
    float light_color[4];       // rgb, ambient
    float specular_shininess[4];// rgb, shininess
    float rotation[4];          // y rotation, unused...
};
static_assert(sizeof(SceneUniform) % 16 == 0);

std::vector<char> readFile(const char* path) {
    std::ifstream file(path, std::ios::ate | std::ios::binary);
    if (!file) { std::cerr << "Cannot open " << path << '\n'; return {}; }
    const size_t size = static_cast<size_t>(file.tellg());
    std::vector<char> data(size);
    file.seekg(0); file.read(data.data(), static_cast<std::streamsize>(size));
    return data;
}
bool makeShader(const std::vector<char>& code, VkShaderModule& module) {
    if (code.empty()) return false;
    VkShaderModuleCreateInfo ci{VK_STRUCTURE_TYPE_SHADER_MODULE_CREATE_INFO};
    ci.codeSize = code.size(); ci.pCode = reinterpret_cast<const uint32_t*>(code.data());
    return vkCreateShaderModule(graphics::internal::context.device, &ci, nullptr, &module) == VK_SUCCESS;
}
bool createBuffer(VkDeviceSize size, VkBufferUsageFlags usage, VmaMemoryUsage memory_usage,
                  VkBuffer& buffer, VmaAllocation& allocation, VmaAllocationCreateFlags flags = 0) {
    VkBufferCreateInfo bi{VK_STRUCTURE_TYPE_BUFFER_CREATE_INFO};
    bi.size = size; bi.usage = usage; bi.sharingMode = VK_SHARING_MODE_EXCLUSIVE;
    VmaAllocationCreateInfo ai{}; ai.usage = memory_usage; ai.flags = flags;
    return vmaCreateBuffer(graphics::internal::context.allocator, &bi, &ai, &buffer, &allocation, nullptr) == VK_SUCCESS;
}
VkCommandPool one_time_pool = VK_NULL_HANDLE;
VkCommandBuffer beginOneTime() {
    auto& c = graphics::internal::context;
    VkCommandBufferAllocateInfo ai{VK_STRUCTURE_TYPE_COMMAND_BUFFER_ALLOCATE_INFO};
    // A transient pool is created locally so application code does not depend on starter internals.
    VkCommandPool pool = VK_NULL_HANDLE;
    VkCommandPoolCreateInfo pi{VK_STRUCTURE_TYPE_COMMAND_POOL_CREATE_INFO};
    pi.queueFamilyIndex = c.graphics_queue_index;
    pi.flags = VK_COMMAND_POOL_CREATE_TRANSIENT_BIT;
    if (vkCreateCommandPool(c.device, &pi, nullptr, &pool) != VK_SUCCESS) return VK_NULL_HANDLE;
    one_time_pool = pool;
    ai.commandPool = pool; ai.level = VK_COMMAND_BUFFER_LEVEL_PRIMARY; ai.commandBufferCount = 1;
    VkCommandBuffer cmd = VK_NULL_HANDLE;
    if (vkAllocateCommandBuffers(c.device, &ai, &cmd) != VK_SUCCESS) { vkDestroyCommandPool(c.device,pool,nullptr); one_time_pool=VK_NULL_HANDLE; return VK_NULL_HANDLE; }
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    begin.flags = VK_COMMAND_BUFFER_USAGE_ONE_TIME_SUBMIT_BIT;
    if (vkBeginCommandBuffer(cmd, &begin) != VK_SUCCESS) { vkDestroyCommandPool(c.device,pool,nullptr); one_time_pool=VK_NULL_HANDLE; return VK_NULL_HANDLE; }
    return cmd;
}
void endOneTime(VkCommandBuffer cmd) {
    auto& c = graphics::internal::context;
    if (!cmd) return;
    vkEndCommandBuffer(cmd);
    VkSubmitInfo si{VK_STRUCTURE_TYPE_SUBMIT_INFO}; si.commandBufferCount = 1; si.pCommandBuffers = &cmd;
    vkQueueSubmit(c.graphics_queue, 1, &si, VK_NULL_HANDLE);
    vkQueueWaitIdle(c.graphics_queue);
    // Command buffer's pool is obtained from the command buffer allocation's known local lifetime.
    // The pool is recovered through a small registry below.
    vkFreeCommandBuffers(c.device, one_time_pool, 1, &cmd);
    vkDestroyCommandPool(c.device, one_time_pool, nullptr);
    one_time_pool = VK_NULL_HANDLE;
}
bool uploadBuffer(const void* data, VkDeviceSize size, VkBufferUsageFlags usage,
                  VkBuffer& dst, VmaAllocation& dst_alloc) {
    VkBuffer staging{}; VmaAllocation staging_alloc{};
    if (!createBuffer(size, VK_BUFFER_USAGE_TRANSFER_SRC_BIT, VMA_MEMORY_USAGE_CPU_ONLY, staging, staging_alloc, VMA_ALLOCATION_CREATE_MAPPED_BIT)) return false;
    VmaAllocationInfo info{}; vmaGetAllocationInfo(graphics::internal::context.allocator, staging_alloc, &info);
    std::memcpy(info.pMappedData, data, static_cast<size_t>(size));
    if (!createBuffer(size, usage | VK_BUFFER_USAGE_TRANSFER_DST_BIT, VMA_MEMORY_USAGE_GPU_ONLY, dst, dst_alloc)) {
        vmaDestroyBuffer(graphics::internal::context.allocator, staging, staging_alloc); return false;
    }
    VkCommandBuffer cmd = beginOneTime();
    if (!cmd) { vmaDestroyBuffer(graphics::internal::context.allocator, staging, staging_alloc); return false; }
    VkBufferCopy copy{0,0,size}; vkCmdCopyBuffer(cmd, staging, dst, 1, &copy);
    endOneTime(cmd);
    vmaDestroyBuffer(graphics::internal::context.allocator, staging, staging_alloc);
    return true;
}
void makeCone(std::vector<Vertex>& vertices, std::vector<uint32_t>& indices) {
    constexpr float pi = 3.14159265358979323846f;
    const float radius=0.7f, bottom=-0.7f, apex=0.7f, height=apex-bottom;
    auto add = [&](float x,float y,float z,float nx,float ny,float nz,float u,float v) {
        vertices.push_back({{x,y,z},{nx,ny,nz},{u,v}});
        indices.push_back(static_cast<uint32_t>(indices.size()));
    };
    for (uint32_t i=0;i<SEGMENTS;++i) {
        float a0=2*pi*i/SEGMENTS, a1=2*pi*(i+1)/SEGMENTS;
        float am=(a0+a1)*0.5f;
        float x0=radius*std::cos(a0), z0=radius*std::sin(a0);
        float x1=radius*std::cos(a1), z1=radius*std::sin(a1);
        float u0=float(i)/SEGMENTS, u1=float(i+1)/SEGMENTS;
        // side triangle: apex, rim point 0, rim point 1
        add(0,apex,0,std::cos(am),radius/height,std::sin(am),(u0+u1)*0.5f,0);
        add(x0,bottom,z0,std::cos(a0),radius/height,std::sin(a0),u0,1);
        add(x1,bottom,z1,std::cos(a1),radius/height,std::sin(a1),u1,1);
        // bottom cap
        add(0,bottom,0,0,-1,0,0.5f,0.5f);
        add(x1,bottom,z1,0,-1,0,0.5f+0.5f*std::cos(a1),0.5f+0.5f*std::sin(a1));
        add(x0,bottom,z0,0,-1,0,0.5f+0.5f*std::cos(a0),0.5f+0.5f*std::sin(a0));
    }
}
bool createGeometry() {
    std::vector<Vertex> vertices; std::vector<uint32_t> indices;
    vertices.reserve(SEGMENTS*6); indices.reserve(SEGMENTS*6);
    makeCone(vertices,indices);
    return uploadBuffer(vertices.data(),vertices.size()*sizeof(Vertex),VK_BUFFER_USAGE_VERTEX_BUFFER_BIT,vertex_buffer,vertex_allocation)
        && uploadBuffer(indices.data(),indices.size()*sizeof(uint32_t),VK_BUFFER_USAGE_INDEX_BUFFER_BIT,index_buffer,index_allocation);
}
bool createTexture() {
    int width=0,height=0,channels=0;
    stbi_uc* pixels=stbi_load(TEXTURE_PATH,&width,&height,&channels,STBI_rgb_alpha);
    if (!pixels) { std::cerr << "Texture load failed: " << TEXTURE_PATH << " : " << stbi_failure_reason() << '\n'; return false; }
    VkDeviceSize size=static_cast<VkDeviceSize>(width)*height*4;
    VkBuffer staging{}; VmaAllocation staging_alloc{};
    if (!createBuffer(size,VK_BUFFER_USAGE_TRANSFER_SRC_BIT,VMA_MEMORY_USAGE_CPU_ONLY,staging,staging_alloc,VMA_ALLOCATION_CREATE_MAPPED_BIT)) { stbi_image_free(pixels); return false; }
    VmaAllocationInfo info{}; vmaGetAllocationInfo(graphics::internal::context.allocator,staging_alloc,&info);
    std::memcpy(info.pMappedData,pixels,static_cast<size_t>(size)); stbi_image_free(pixels);
    VkImageCreateInfo image{VK_STRUCTURE_TYPE_IMAGE_CREATE_INFO};
    image.imageType=VK_IMAGE_TYPE_2D; image.format=VK_FORMAT_R8G8B8A8_SRGB;
    image.extent={static_cast<uint32_t>(width),static_cast<uint32_t>(height),1};
    image.mipLevels=1; image.arrayLayers=1; image.samples=VK_SAMPLE_COUNT_1_BIT;
    image.tiling=VK_IMAGE_TILING_OPTIMAL; image.usage=VK_IMAGE_USAGE_TRANSFER_DST_BIT|VK_IMAGE_USAGE_SAMPLED_BIT;
    image.sharingMode=VK_SHARING_MODE_EXCLUSIVE; image.initialLayout=VK_IMAGE_LAYOUT_UNDEFINED;
    VmaAllocationCreateInfo alloc{}; alloc.usage=VMA_MEMORY_USAGE_GPU_ONLY;
    if (vmaCreateImage(graphics::internal::context.allocator,&image,&alloc,&texture_image,&texture_allocation,nullptr)!=VK_SUCCESS) {
        vmaDestroyBuffer(graphics::internal::context.allocator,staging,staging_alloc); return false;
    }
    VkCommandBuffer cmd=beginOneTime(); if (!cmd) { vmaDestroyBuffer(graphics::internal::context.allocator,staging,staging_alloc); return false; }
    VkImageMemoryBarrier barrier{VK_STRUCTURE_TYPE_IMAGE_MEMORY_BARRIER};
    barrier.oldLayout=VK_IMAGE_LAYOUT_UNDEFINED; barrier.newLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL;
    barrier.srcQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED; barrier.dstQueueFamilyIndex=VK_QUEUE_FAMILY_IGNORED;
    barrier.image=texture_image; barrier.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    barrier.dstAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TOP_OF_PIPE_BIT,VK_PIPELINE_STAGE_TRANSFER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    VkBufferImageCopy region{}; region.imageSubresource={VK_IMAGE_ASPECT_COLOR_BIT,0,0,1};
    region.imageExtent={static_cast<uint32_t>(width),static_cast<uint32_t>(height),1};
    vkCmdCopyBufferToImage(cmd,staging,texture_image,VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL,1,&region);
    barrier.oldLayout=VK_IMAGE_LAYOUT_TRANSFER_DST_OPTIMAL; barrier.newLayout=VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL;
    barrier.srcAccessMask=VK_ACCESS_TRANSFER_WRITE_BIT; barrier.dstAccessMask=VK_ACCESS_SHADER_READ_BIT;
    vkCmdPipelineBarrier(cmd,VK_PIPELINE_STAGE_TRANSFER_BIT,VK_PIPELINE_STAGE_FRAGMENT_SHADER_BIT,0,0,nullptr,0,nullptr,1,&barrier);
    endOneTime(cmd); vmaDestroyBuffer(graphics::internal::context.allocator,staging,staging_alloc);
    VkImageViewCreateInfo vi{VK_STRUCTURE_TYPE_IMAGE_VIEW_CREATE_INFO};
    vi.image=texture_image; vi.viewType=VK_IMAGE_VIEW_TYPE_2D; vi.format=VK_FORMAT_R8G8B8A8_SRGB;
    vi.subresourceRange={VK_IMAGE_ASPECT_COLOR_BIT,0,1,0,1};
    if (vkCreateImageView(graphics::internal::context.device,&vi,nullptr,&texture_view)!=VK_SUCCESS) return false;
    VkSamplerCreateInfo si{VK_STRUCTURE_TYPE_SAMPLER_CREATE_INFO};
    si.magFilter=VK_FILTER_LINEAR; si.minFilter=VK_FILTER_LINEAR;
    si.addressModeU=si.addressModeV=si.addressModeW=VK_SAMPLER_ADDRESS_MODE_REPEAT;
    si.anisotropyEnable=VK_FALSE; si.maxAnisotropy=1.0f; si.borderColor=VK_BORDER_COLOR_INT_OPAQUE_BLACK;
    si.unnormalizedCoordinates=VK_FALSE; si.compareEnable=VK_FALSE; si.mipmapMode=VK_SAMPLER_MIPMAP_MODE_LINEAR;
    return vkCreateSampler(graphics::internal::context.device,&si,nullptr,&texture_sampler)==VK_SUCCESS;
}
bool createUniformAndDescriptors() {
    auto& c=graphics::internal::context;
    VkPhysicalDeviceProperties props{}; vkGetPhysicalDeviceProperties(c.physical_device,&props);
    uniform_stride=(sizeof(SceneUniform)+props.limits.minUniformBufferOffsetAlignment-1)&~(props.limits.minUniformBufferOffsetAlignment-1);
    if (!createBuffer(uniform_stride,VK_BUFFER_USAGE_UNIFORM_BUFFER_BIT,VMA_MEMORY_USAGE_CPU_TO_GPU,uniform_buffer,uniform_allocation,VMA_ALLOCATION_CREATE_MAPPED_BIT)) return false;
    VmaAllocationInfo ai{}; vmaGetAllocationInfo(c.allocator,uniform_allocation,&ai); uniform_mapped=ai.pMappedData;
    VkDescriptorSetLayoutBinding bindings[2]{};
    bindings[0].binding=0; bindings[0].descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; bindings[0].descriptorCount=1; bindings[0].stageFlags=VK_SHADER_STAGE_VERTEX_BIT|VK_SHADER_STAGE_FRAGMENT_BIT;
    bindings[1].binding=1; bindings[1].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; bindings[1].descriptorCount=1; bindings[1].stageFlags=VK_SHADER_STAGE_FRAGMENT_BIT;
    VkDescriptorSetLayoutCreateInfo li{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_LAYOUT_CREATE_INFO}; li.bindingCount=2; li.pBindings=bindings;
    if(vkCreateDescriptorSetLayout(c.device,&li,nullptr,&descriptor_set_layout)!=VK_SUCCESS) return false;
    VkDescriptorPoolSize sizes[2]={{VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC,1},{VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER,1}};
    VkDescriptorPoolCreateInfo pi{VK_STRUCTURE_TYPE_DESCRIPTOR_POOL_CREATE_INFO}; pi.maxSets=1; pi.poolSizeCount=2; pi.pPoolSizes=sizes;
    if(vkCreateDescriptorPool(c.device,&pi,nullptr,&descriptor_pool)!=VK_SUCCESS) return false;
    VkDescriptorSetAllocateInfo dai{VK_STRUCTURE_TYPE_DESCRIPTOR_SET_ALLOCATE_INFO}; dai.descriptorPool=descriptor_pool; dai.descriptorSetCount=1; dai.pSetLayouts=&descriptor_set_layout;
    if(vkAllocateDescriptorSets(c.device,&dai,&descriptor_set)!=VK_SUCCESS) return false;
    VkDescriptorBufferInfo dbi{uniform_buffer,0,sizeof(SceneUniform)};
    VkDescriptorImageInfo dii{texture_sampler,texture_view,VK_IMAGE_LAYOUT_SHADER_READ_ONLY_OPTIMAL};
    VkWriteDescriptorSet writes[2]{};
    writes[0]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; writes[0].dstSet=descriptor_set; writes[0].dstBinding=0; writes[0].descriptorCount=1; writes[0].descriptorType=VK_DESCRIPTOR_TYPE_UNIFORM_BUFFER_DYNAMIC; writes[0].pBufferInfo=&dbi;
    writes[1]={VK_STRUCTURE_TYPE_WRITE_DESCRIPTOR_SET}; writes[1].dstSet=descriptor_set; writes[1].dstBinding=1; writes[1].descriptorCount=1; writes[1].descriptorType=VK_DESCRIPTOR_TYPE_COMBINED_IMAGE_SAMPLER; writes[1].pImageInfo=&dii;
    vkUpdateDescriptorSets(c.device,2,writes,0,nullptr);
    return true;
}
bool createPipeline() {
    auto& c=graphics::internal::context;
    if(!makeShader(readFile("shaders/cone.vert.spv"),vertex_shader)||!makeShader(readFile("shaders/cone.frag.spv"),fragment_shader)) return false;
    VkPipelineShaderStageCreateInfo stages[2]{};
    stages[0]={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}; stages[0].stage=VK_SHADER_STAGE_VERTEX_BIT; stages[0].module=vertex_shader; stages[0].pName="main";
    stages[1]={VK_STRUCTURE_TYPE_PIPELINE_SHADER_STAGE_CREATE_INFO}; stages[1].stage=VK_SHADER_STAGE_FRAGMENT_BIT; stages[1].module=fragment_shader; stages[1].pName="main";
    VkVertexInputBindingDescription binding{0,sizeof(Vertex),VK_VERTEX_INPUT_RATE_VERTEX};
    VkVertexInputAttributeDescription attrs[3]={{0,0,VK_FORMAT_R32G32B32_SFLOAT,offsetof(Vertex,position)},{1,0,VK_FORMAT_R32G32B32_SFLOAT,offsetof(Vertex,normal)},{2,0,VK_FORMAT_R32G32_SFLOAT,offsetof(Vertex,uv)}};
    VkPipelineVertexInputStateCreateInfo vi{VK_STRUCTURE_TYPE_PIPELINE_VERTEX_INPUT_STATE_CREATE_INFO}; vi.vertexBindingDescriptionCount=1; vi.pVertexBindingDescriptions=&binding; vi.vertexAttributeDescriptionCount=3; vi.pVertexAttributeDescriptions=attrs;
    VkPipelineInputAssemblyStateCreateInfo ia{VK_STRUCTURE_TYPE_PIPELINE_INPUT_ASSEMBLY_STATE_CREATE_INFO}; ia.topology=VK_PRIMITIVE_TOPOLOGY_TRIANGLE_LIST;
    VkPipelineViewportStateCreateInfo vs{VK_STRUCTURE_TYPE_PIPELINE_VIEWPORT_STATE_CREATE_INFO}; vs.viewportCount=1; vs.scissorCount=1;
    VkDynamicState dyns[]={VK_DYNAMIC_STATE_VIEWPORT,VK_DYNAMIC_STATE_SCISSOR};
    VkPipelineDynamicStateCreateInfo ds{VK_STRUCTURE_TYPE_PIPELINE_DYNAMIC_STATE_CREATE_INFO}; ds.dynamicStateCount=2; ds.pDynamicStates=dyns;
    VkPipelineRasterizationStateCreateInfo rs{VK_STRUCTURE_TYPE_PIPELINE_RASTERIZATION_STATE_CREATE_INFO}; rs.polygonMode=VK_POLYGON_MODE_FILL; rs.cullMode=VK_CULL_MODE_NONE; rs.frontFace=VK_FRONT_FACE_COUNTER_CLOCKWISE; rs.lineWidth=1;
    VkPipelineMultisampleStateCreateInfo ms{VK_STRUCTURE_TYPE_PIPELINE_MULTISAMPLE_STATE_CREATE_INFO}; ms.rasterizationSamples=VK_SAMPLE_COUNT_1_BIT;
    VkPipelineDepthStencilStateCreateInfo dss{VK_STRUCTURE_TYPE_PIPELINE_DEPTH_STENCIL_STATE_CREATE_INFO}; dss.depthTestEnable=VK_TRUE; dss.depthWriteEnable=VK_TRUE; dss.depthCompareOp=VK_COMPARE_OP_LESS;
    VkPipelineColorBlendAttachmentState ba{}; ba.colorWriteMask=VK_COLOR_COMPONENT_R_BIT|VK_COLOR_COMPONENT_G_BIT|VK_COLOR_COMPONENT_B_BIT|VK_COLOR_COMPONENT_A_BIT;
    VkPipelineColorBlendStateCreateInfo bs{VK_STRUCTURE_TYPE_PIPELINE_COLOR_BLEND_STATE_CREATE_INFO}; bs.attachmentCount=1; bs.pAttachments=&ba;
    VkPipelineLayoutCreateInfo pli{VK_STRUCTURE_TYPE_PIPELINE_LAYOUT_CREATE_INFO}; pli.setLayoutCount=1; pli.pSetLayouts=&descriptor_set_layout;
    if(vkCreatePipelineLayout(c.device,&pli,nullptr,&pipeline_layout)!=VK_SUCCESS) return false;
    VkGraphicsPipelineCreateInfo gp{VK_STRUCTURE_TYPE_GRAPHICS_PIPELINE_CREATE_INFO}; gp.stageCount=2; gp.pStages=stages; gp.pVertexInputState=&vi; gp.pInputAssemblyState=&ia; gp.pViewportState=&vs; gp.pRasterizationState=&rs; gp.pMultisampleState=&ms; gp.pDepthStencilState=&dss; gp.pColorBlendState=&bs; gp.pDynamicState=&ds; gp.layout=pipeline_layout; gp.renderPass=c.render_pass; gp.subpass=0;
    return vkCreateGraphicsPipelines(c.device,VK_NULL_HANDLE,1,&gp,nullptr,&graphics_pipeline)==VK_SUCCESS;
}
void destroyResources() {
    auto& c=graphics::internal::context; if(!c.device) return;
    if(graphics_pipeline) vkDestroyPipeline(c.device,graphics_pipeline,nullptr);
    if(pipeline_layout) vkDestroyPipelineLayout(c.device,pipeline_layout,nullptr);
    if(vertex_shader) vkDestroyShaderModule(c.device,vertex_shader,nullptr);
    if(fragment_shader) vkDestroyShaderModule(c.device,fragment_shader,nullptr);
    if(descriptor_pool) vkDestroyDescriptorPool(c.device,descriptor_pool,nullptr);
    if(descriptor_set_layout) vkDestroyDescriptorSetLayout(c.device,descriptor_set_layout,nullptr);
    if(texture_sampler) vkDestroySampler(c.device,texture_sampler,nullptr);
    if(texture_view) vkDestroyImageView(c.device,texture_view,nullptr);
    if(texture_image) vmaDestroyImage(c.allocator,texture_image,texture_allocation);
    if(vertex_buffer) vmaDestroyBuffer(c.allocator,vertex_buffer,vertex_allocation);
    if(index_buffer) vmaDestroyBuffer(c.allocator,index_buffer,index_allocation);
    if(uniform_buffer) vmaDestroyBuffer(c.allocator,uniform_buffer,uniform_allocation);
    vertex_buffer=index_buffer=uniform_buffer=VK_NULL_HANDLE;
    texture_image=VK_NULL_HANDLE; texture_view=VK_NULL_HANDLE; texture_sampler=VK_NULL_HANDLE;
    graphics_pipeline = VK_NULL_HANDLE;
    pipeline_layout = VK_NULL_HANDLE;
    vertex_shader = VK_NULL_HANDLE;
    fragment_shader = VK_NULL_HANDLE;
    descriptor_pool=VK_NULL_HANDLE; descriptor_set_layout=VK_NULL_HANDLE; uniform_mapped=nullptr;
}
}

bool initialize() {
    if(!createGeometry()) { std::cerr<<"Geometry creation failed\n"; return false; }
    if(!createTexture()) { std::cerr<<"Texture creation failed\n"; return false; }
    if(!createUniformAndDescriptors()) { std::cerr<<"Uniform/descriptors creation failed\n"; return false; }
    if(!createPipeline()) { std::cerr<<"Pipeline creation failed\n"; return false; }
    return true;
}
void shutdown() {
    vkDeviceWaitIdle(graphics::internal::context.device);
    destroyResources();
}
void update(double time) {
    ImGui::Begin("Textured cone");
    ImGui::Text("Lab 3 - texture mapping");
    ImGui::Text("Texture: assets/cone_texture.png");
    ImGui::SliderFloat("Rotation", &rotation_y, -3.14f, 3.14f);
    ImGui::Separator();
    ImGui::Text("Camera");
    ImGui::SliderFloat("Camera X",&camera_x,-5,5); ImGui::SliderFloat("Camera Y",&camera_y,-5,5); ImGui::SliderFloat("Camera Z",&camera_z,-8,8);
    ImGui::SliderFloat("Yaw",&camera_yaw,-3.14f,3.14f); ImGui::SliderFloat("Pitch",&camera_pitch,-1.5f,1.5f); ImGui::SliderFloat("FOV",&fov,0.3f,2.2f);
    ImGui::Separator();
    ImGui::Text("Directional light");
    ImGui::SliderFloat("Light X",&light_x,-1,1); ImGui::SliderFloat("Light Y",&light_y,-1,1); ImGui::SliderFloat("Light Z",&light_z,-1,1);
    ImGui::ColorEdit3("Light color",&light_r); ImGui::SliderFloat("Intensity",&light_intensity,0,2); ImGui::SliderFloat("Ambient",&ambient,0,1);
    ImGui::SliderFloat("Shininess",&shininess,1,128); ImGui::ColorEdit3("Specular",&spec_r);
    ImGui::End();
    (void)time;
}
void render(const graphics::internal::FrameData& fd) {
    auto& c=graphics::internal::context; if(fd.command_buffer==VK_NULL_HANDLE) return;
    SceneUniform u{};
    u.camera[0]=camera_x; u.camera[1]=camera_y; u.camera[2]=camera_z; u.camera[3]=camera_yaw;
    u.camera_projection[0]=camera_pitch; u.camera_projection[1]=fov;
    u.camera_projection[2]=c.swapchain_extent.height ? float(c.swapchain_extent.width)/float(c.swapchain_extent.height) : 1.0f;
    u.light_direction[0]=light_x; u.light_direction[1]=light_y; u.light_direction[2]=light_z; u.light_direction[3]=light_intensity;
    u.light_color[0]=light_r; u.light_color[1]=light_g; u.light_color[2]=light_b; u.light_color[3]=ambient;
    u.specular_shininess[0]=spec_r; u.specular_shininess[1]=spec_g; u.specular_shininess[2]=spec_b; u.specular_shininess[3]=shininess;
    u.rotation[0]=rotation_y;
    std::memcpy(uniform_mapped,&u,sizeof(u));
    vkResetCommandBuffer(fd.command_buffer,0);
    VkCommandBufferBeginInfo begin{VK_STRUCTURE_TYPE_COMMAND_BUFFER_BEGIN_INFO};
    if(vkBeginCommandBuffer(fd.command_buffer,&begin)!=VK_SUCCESS) return;
    VkClearValue clears[2]{};
    clears[0].color.float32[0]=0.05f; clears[0].color.float32[1]=0.05f;
    clears[0].color.float32[2]=0.08f; clears[0].color.float32[3]=1.0f;
    clears[1].depthStencil.depth=1.0f;
    VkRenderPassBeginInfo rp{VK_STRUCTURE_TYPE_RENDER_PASS_BEGIN_INFO}; rp.renderPass=c.render_pass; rp.framebuffer=fd.framebuffer; rp.renderArea.extent=c.swapchain_extent; rp.clearValueCount=2; rp.pClearValues=clears;
    vkCmdBeginRenderPass(fd.command_buffer,&rp,VK_SUBPASS_CONTENTS_INLINE);
    VkViewport vp{0,0,float(c.swapchain_extent.width),float(c.swapchain_extent.height),0,1}; vkCmdSetViewport(fd.command_buffer,0,1,&vp);
    VkRect2D sc{{0,0},c.swapchain_extent}; vkCmdSetScissor(fd.command_buffer,0,1,&sc);
    vkCmdBindPipeline(fd.command_buffer,VK_PIPELINE_BIND_POINT_GRAPHICS,graphics_pipeline);
    uint32_t dynamic_offset=0;
    vkCmdBindDescriptorSets(fd.command_buffer,VK_PIPELINE_BIND_POINT_GRAPHICS,pipeline_layout,0,1,&descriptor_set,1,&dynamic_offset);
    VkDeviceSize offset=0; vkCmdBindVertexBuffers(fd.command_buffer,0,1,&vertex_buffer,&offset);
    vkCmdBindIndexBuffer(fd.command_buffer,index_buffer,0,VK_INDEX_TYPE_UINT32);
    vkCmdDrawIndexed(fd.command_buffer,SEGMENTS*6,1,0,0,0);
    vkCmdEndRenderPass(fd.command_buffer); vkEndCommandBuffer(fd.command_buffer);
}
} // namespace application
